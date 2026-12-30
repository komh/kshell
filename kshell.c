#define INCL_VIO
#define INCL_DOS
#define INCL_DOSERRORS
#define INCL_WIN
#define INCL_GPI
#include <os2.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <process.h>
#include <io.h>
#include <direct.h>
#include <alloca.h>

#include <uconv.h>

#include "ft2lib.h"

#include "kshell.h"
#include "viodmn.h"
#include "viosub.h"

#ifdef DEBUG

static char szLogName[] = "_:\\kshell.log";

#define dprintf( ... ) \
{\
    time_t t; \
    struct tm tm; \
    FILE *fp;\
    if( szLogName[ 0 ] == '_') \
    { \
        ULONG ulDrv; \
        DosQuerySysInfo( QSV_BOOT_DRIVE, QSV_BOOT_DRIVE, &ulDrv, sizeof( ulDrv )); \
        szLogName[ 0 ] = 'A' - 1 + ulDrv; \
    } \
    fp = fopen(szLogName, "at");\
    time( &t ); \
    tm = *localtime( &t ); \
    fprintf( fp, "%04d-%02d-%02d %02d:%02d:%02d ", \
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, \
             tm.tm_hour, tm.tm_min, tm.tm_sec ); \
    fprintf( fp, __VA_ARGS__ );\
    fclose( fp );\
}
#else
#define dprintf( ... )
#endif

#define PRF_APP         "KSHELL"
#define PRF_KEY_CP      "CODEPAGE"
#define PRF_KEY_FONT    "FONT"
#define PRF_KEY_SIZE    "SIZE"
#define PRF_KEY_HEIGHT  "HEIGHT"
#define PRF_KEY_WIDTH   "WIDTH"
#define PRF_KEY_FT2LIB  "FT2LIB"

#define DEFAULT_CODEPAGE    0
#define DEFAULT_FONT_FACE   "GulimChe"
#define DEFAULT_CHAR_PTS    12
#define DEFAULT_CHAR_HEIGHT 16
#define DEFAULT_CHAR_WIDTH  8

#define BASE_TITLE      "KShell"

static VIOMODEINFO  m_vmi;

#define DEFAULT_SCROLLBACK_LINES    1000
#define MAX_SCROLLBACK_LINES        10000

static LONG m_lScrollBackLines = DEFAULT_SCROLLBACK_LINES;

#define VIO_CISIZE      ( sizeof( USHORT ) * 2 + sizeof( VIOCURSORINFO ))

#define MAX_CP_NAME     12      // maximum length of a codepage name
#define MAX_CP_SPEC     64      // maximum length of a UconvObject codepage specifier

static ATOM     m_cfUnicode;    // atom for "text/unicode" clipboard format

static FATTRS   m_fat;
static FIXED    m_fxPointSize;
static LONG     m_lHoriFontRes;
static LONG     m_lVertFontRes;
static LONG     m_lCharHeight;
static LONG     m_lMaxDescender;

static PBYTE    m_pVioBuf = NULL;
static CHAR     m_szPipeName[ PIPE_VIODMN_LEN ];
static CHAR     m_szPid[ 20 ];

static HEV      m_hevVioDmn;

static PID      m_pidVioDmn;
static ULONG    m_sidVioDmn;

static BOOL     m_afDBCSLeadByte[ 256 ] = { FALSE, };
static BOOL     m_fDBCSEnv = FALSE;

static PPOINTL  m_aptlPos;
static PLONG    m_alXInc;

#define DEFAULT_ROWS    25
#define MIN_ROWS        10

#define DEFAULT_COLS    80
#define MIN_COLS        40

#define X_Vio2Win( xVio ) ( m_aptlPos[ xVio ].x )
#define GetCharWidth( x ) ( m_alXInc[ x ])

#define isDBCSEnv() ( m_fDBCSEnv )

#ifndef min
#define min( a, b ) (( a ) < ( b ) ? ( a ) : ( b ))
#endif

#ifndef max
#define max( a, b ) (( a ) > ( b ) ? ( a ) : ( b ))
#endif

static ULONG    m_ulSGID = ( ULONG )-1;
static HPIPE    m_hpipeVioSub = NULLHANDLE;
static TID      m_tidPipeThread = 0;
static HAB      m_hab = NULLHANDLE;

// parameters of KSHELLM_SCROLLWINDOW
typedef struct _SCROLLWINDOWPARAM
{
    LONG    lDx;
    LONG    lDy;
    BOOL    fRect;
    RECTL   rcl;
} SCROLLWINDOWPARAM, *PSCROLLWINDOWPARAM;

// Code inserted at the beginning of PROMPT. viosub sends ESC]7;CWD ESC\ (ST)
// after ESC]7;ESC\ (ST). ESC[s and ESC[u hide ]7;\ on the other ANSI
// terminals, which do not understand OSC
#define PROMPT_CWD_CODE     "$e[s$e]7;$e\\$e[u"
#define PROMPT_DEFAULT      "[$p]"

// full paths of KShell and viodmn, because the current directory is changed.
// viodmn is searched in PATH if it is not in the directory of KShell
static CHAR     m_szKShellExe[ CCHMAXPATH ];
static CHAR     m_szVioDmnExe[ CCHMAXPATH ];

// the start directory, because the current directory is changed
static CHAR     m_szStartDir[ CCHMAXPATH ];

#define STATE_LOADED     1L
#define STATE_FAILED     0L
#define STATE_UNKNOWN   -1L

static LONG     m_lFt2LibLoadState = STATE_UNKNOWN;
static BOOL     m_fUseFt2Lib = FALSE;

static PFNWP    m_pfnOldFrameWndProc = NULL;

PFNENABLEFONTENGINE     ksEnableFontEngine;
PFNSETCOLOR             ksSetColor;
PFNSETBACKCOLOR         ksSetBackColor;
PFNCHARSTRINGPOSAT      ksCharStringPosAt;
PFNQUERYCHARSTRINGPOSAT ksQueryCharStringPosAt;
PFNCREATELOGFONT        ksCreateLogFont;
PFNSETCHARSET           ksSetCharSet;
PFNSETCHARBOX           ksSetCharBox;
PFNQUERYFONTMETRICS     ksQueryFontMetrics;
PFNBEGINPAINT           ksBeginPaint;
PFNENDPAINT             ksEndPaint;
PFNGETPS                ksGetPS;
PFNGETSCREENPS          ksGetScreenPS;
PFNRELEASEPS            ksReleasePS;

static BOOL init( VOID );
static VOID done( VOID );

static VOID initDBCSEnv( USHORT usCP );
static VOID calcXInfo( HWND hwnd, LONG lXChars );
static VOID initFrame( HWND hwndFrame );

#define     isDBCSLeadByte( uch ) ( m_afDBCSLeadByte[( BYTE )( uch )])

static BOOL callVioDmn( USHORT usMsg );

static BOOL startVioDmn( VOID );
static VOID releaseCurDirs( VOID );
static VOID waitVioDmn( VOID );

static VOID initPipeThreadForVioSub( HWND hwnd );
static VOID donePipeThreadForVioSub( VOID );

static VOID setTitle( HWND hwnd );
static VOID updateWindow( HWND hwnd, PRECTL prcl );

static VOID initScrollBackMode( HWND hwnd );
static VOID doneScrollBackMode( HWND hwnd );

static VOID initMarkingMode( HWND hwnd );
static VOID doneMarkingMode( HWND hwnd );

static VOID invertRect( HPS hps, PPOINTS pptsStart, PPOINTS pptsEnd, PPOINTS pptsEndNew );

static VOID insertCBText( HWND hwnd, PSZ pszCBText );
static VOID copyFromClipbrd( HWND hwnd );
static VOID copyToClipbrd( HWND hwnd, BOOL fAll );

static VOID setFontMode( VOID );

static MRESULT EXPENTRY frameWndProc( HWND, ULONG, MPARAM, MPARAM );
static MRESULT EXPENTRY windowProc( HWND, ULONG, MPARAM, MPARAM );

static ULONG _System exitHandler( PEXCEPTIONREPORTRECORD p1, PEXCEPTIONREGISTRATIONRECORD p2, PCONTEXTRECORD p3, PVOID pv )
{
    if( p1->ExceptionNum == XCPT_PROCESS_TERMINATE )
        donePipeThreadForVioSub();

    return XCPT_CONTINUE_SEARCH;
}

static char *parseEnvOpt( const char *name, int *pargc, char ***pargv )
{
    char *envOpt;
    int argc;
    char **argv;

    envOpt = getenv( name );
    if( envOpt != NULL )
    {
        char *p;
        int i;

        envOpt = strdup( envOpt );
        argc = 1;
        for( p = strchr( envOpt, ' '); p != NULL; p = strchr( p + 1, ' '))
        {
            argc++;
            *p = '\0';
        }

        argv = calloc( sizeof( char * ), argc + *pargc );

        // program name first
        argv[ 0 ] = ( *pargv )[ 0 ];

        // env opt next
        for( i = 0, p = envOpt; i < argc; i++, p += strlen( p ) + 1 )
            argv[ 1 + i ] = p;

        // command line last
        for( i = 1; i < *pargc; i++ )
            argv[ argc + i ] = ( *pargv )[ i ];

        *pargc = argc + *pargc;
        *pargv = argv;
    }

    return envOpt;
}

int main( int argc, char *argv[])
{
    EXCEPTIONREGISTRATIONRECORD xcptRec = { 0, };
    HAB      hab;
    HMQ      hmq;
    ULONG    flFrameFlags;
    HWND     hwndFrame;
    HWND     hwndClient;
    QMSG     qm;
    HATOMTBL hSATbl;        // handle to system atom table
    int      rows = DEFAULT_ROWS;
    int      cols = DEFAULT_COLS;
    int      result = 0;
    int      i;

    char *kshellOpt;
    char **oldArgv = argv;

    kshellOpt = parseEnvOpt("KSHELLOPT", &argc, &argv );

    for( i = 1; i < argc; i++ )
    {
        if( strcmp( argv[ i ], "-rows") == 0 && i + 1 < argc )
        {
            rows = atoi( argv[ ++i ]);
            if( rows < MIN_ROWS )
                rows = MIN_ROWS;
        }
        else if( strcmp( argv[ i ], "-cols") == 0 && i + 1 < argc )
        {
            cols = atoi( argv[ ++i ]);
            if( cols < MIN_COLS )
                cols = MIN_COLS;
        }
        else if( strcmp( argv[ i ], "-sblines") == 0 && i + 1 < argc )
        {
            int sblines = atoi( argv[ ++i ]);

            if( sblines < 1 )
                sblines = DEFAULT_SCROLLBACK_LINES;
            else if( sblines > MAX_SCROLLBACK_LINES )
                sblines = MAX_SCROLLBACK_LINES;

            m_lScrollBackLines = sblines;
        }
    }

    init();

    if( !startVioDmn())
    {
        result = 1;
        goto main_exit;
    }

    // viodmn and the shell inherited the current directory
    releaseCurDirs();

    waitVioDmn();

    if( callVioDmn( MSG_VIOINFO ))
    {
        result = 2;
        goto main_exit;
    }

    memcpy( &m_vmi, m_pVioBuf, sizeof( VIOMODEINFO ));
    m_vmi.vres = m_vmi.vres / m_vmi.row * rows;
    m_vmi.hres = m_vmi.hres / m_vmi.col * cols;
    m_vmi.row = rows;
    m_vmi.col = cols;

    if( callVioDmn( MSG_SGID ))
    {
        result = 3;
        goto main_exit;
    }

    xcptRec.ExceptionHandler = ( ERR )exitHandler;
    DosSetExceptionHandler( &xcptRec );

    memcpy( &m_ulSGID, m_pVioBuf, sizeof( ULONG ));

    hab = WinInitialize( 0 );
    m_hab = hab;

    hmq = WinCreateMsgQueue( hab, 0);

    WinRegisterClass(
        hab,
        WC_KSHELL,
        windowProc,
        CS_SIZEREDRAW,
        sizeof( PVOID )
    );

    flFrameFlags = FCF_SYSMENU | FCF_TITLEBAR | FCF_TASKLIST | FCF_SIZEBORDER |
                   FCF_VERTSCROLL | FCF_ICON | FCF_MINMAX;

    hwndFrame = WinCreateStdWindow(
                HWND_DESKTOP,               // parent window handle
                WS_VISIBLE,                 // frame window style
                &flFrameFlags,              // window style
                WC_KSHELL,                  // class name
                BASE_TITLE,                 // window title
                0L,                         // default client style
                NULLHANDLE,                 // resource in exe file
                ID_KSHELL,                  // frame window id
                &hwndClient                 // client window handle
                );

    m_pfnOldFrameWndProc = WinSubclassWindow( hwndFrame, frameWndProc );

    // assume not failing
    initPipeThreadForVioSub( hwndClient );

    initFrame( hwndFrame );

    // Register the Unicode clipboard format
    hSATbl      = WinQuerySystemAtomTable();
    m_cfUnicode = WinAddAtom( hSATbl, "text/unicode");

    while( WinGetMsg( hab, &qm, NULLHANDLE, 0, 0 ))
        WinDispatchMsg( hab, &qm );

    donePipeThreadForVioSub();

    // Deregister the Unicode clipboard format
    WinDeleteAtom( hSATbl, m_cfUnicode );

    WinSubclassWindow( hwndFrame, m_pfnOldFrameWndProc );

    WinDestroyWindow( hwndFrame );

    WinDestroyMsgQueue( hmq );
    WinTerminate( hab );

    DosUnsetExceptionHandler( &xcptRec );

main_exit:
    done();

    if( oldArgv != argv )
        free( argv );

    free( kshellOpt );

    return result;
}

static VOID convertVio2Win( PRECTL prcl )
{
    prcl->xLeft = X_Vio2Win( prcl->xLeft );
    prcl->yBottom = ( m_vmi.row - prcl->yBottom - 1 ) * m_lCharHeight;
    prcl->xRight = X_Vio2Win( prcl->xRight + 1 );
    prcl->yTop = ( m_vmi.row - prcl->yTop ) * m_lCharHeight;
}

static int findXCol( int x )
{
    int left = 0;
    int right = m_vmi.col - 1;
    int key = ( left + right ) / 2;

    while(( left < right ) && ( x < m_aptlPos[ key ].x || x >= m_aptlPos[ key + 1 ].x ))
    {
        if( x < m_aptlPos[ key ].x )
            right = key - 1;
        else
            left = key + 1;

        key = ( left + right ) / 2;
    }

    return key;
}

#define X_Win2Vio( x ) findXCol( x )
#define Y_Win2Vio( y ) (( int )( m_vmi.row - (( y ) / m_lCharHeight ) - 1 ))

#define KSHELL_SCROLLBACK_LINES m_lScrollBackLines

#define KSM_NORMAL      0L
#define KSM_SCROLLBACK  1L
#define KSM_MARKING     2L

typedef struct tagKSHELLDATA
{
    USHORT  x;
    USHORT  y;
    VIOCURSORINFO ci;
    PVOID   pVioBuf;
    PVOID   pScrollBackBuf;
    PVOID   pMarkingBuf;
    PBYTE   pbCont;
    PBYTE   pbScrollBackCont;
    USHORT  usBaseLineOfVioBuf;
    USHORT  usBaseLineOfScrollBackBuf;
    USHORT  usLastLineOfScrollBackBuf;
    ULONG   ulBufSize;
    ULONG   ulKShellMode;
    ULONG   ulKShellModePrev;
    BOOL    fMarking;
    BOOL    fUpdateInvertRect;
    POINTS  ptsStart;
    POINTS  ptsEnd;
    HWND    hwndPopup;
#define MAX_CSI_PARAMS  16
    BOOL    fESC;
    BOOL    fCSI;
    LONG    alCSIParams[ MAX_CSI_PARAMS ];
    LONG    lCSIParamIndex;
    BOOL    fOSC;
    BOOL    fOSCESC;
    CHAR    achOSC[ CCHMAXPATH + 8 ];
    LONG    lOSCLen;
    BOOL    fESCGlyph;
    CHAR    szCwd[ CCHMAXPATH ];    // CWD of the shell, accessed only by PM thread
    CHAR    szProcInfo[ CCHMAXPATH + 8 ];   // depth and name of the running process
    BOOL    fIntensity;
    BOOL    fBlinking;
    LONG    lFgColor;
    LONG    lBgColor;
    USHORT  usSavedX;
    USHORT  usSavedY;
    BOOL    fInitFrame;
    BOOL    fAnsiEnabled;
    PVOID   pLVB;
    USHORT  usLVBLen;
    BOOL    fFt2LibBug;
} KSHELLDATA, *PKSHELLDATA;

#define getPtrOfUpdateBuf( pKShellData ) \
    ( pKShellData->ulKShellMode == KSM_SCROLLBACK ? \
      (( PVOID )(( PUSHORT )( pKShellData->pScrollBackBuf ) + \
                            ( pKShellData->usBaseLineOfScrollBackBuf * m_vmi.col ))) : \
      pKShellData->ulKShellMode == KSM_MARKING ? \
      (( PVOID )( pKShellData->pMarkingBuf )) : \
      (( PVOID )(( PUSHORT )( pKShellData->pVioBuf ) + \
                            ( pKShellData->usBaseLineOfVioBuf * m_vmi.col ))))

#define getPtrOfVioBuf( pKShellData ) \
    (( PVOID )(( PUSHORT )( pKShellData->pVioBuf ) + \
                          ( pKShellData->usBaseLineOfVioBuf * m_vmi.col )))

#define allocCont( l ) calloc((( l ) / 8 + 1 ), sizeof( BYTE ))
#define freeCont( l ) free(( l ))
#define isCont( p, l ) (( p )[( l ) / 8 ] & ( 1 << (( l ) % 8 )))
#define setCont( p, l ) (( p )[( l ) / 8 ] |= ( 1 << (( l ) % 8 )))
#define clrCont( p, l ) (( p )[( l ) / 8 ] &= ~( 1 << (( l ) % 8 )))

static VOID moveBaseLineOfVioBuf( HWND hwnd, SHORT sLines )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );
    HWND        hwndVertScroll = WinWindowFromID( WinQueryWindow( hwnd, QW_PARENT ), FID_VERTSCROLL );

    pKShellData->usBaseLineOfVioBuf += sLines;

    if( pKShellData->ulKShellMode == KSM_NORMAL )
    {
        // use WinPostMsg() instead of WinSendMsg() because the latter cause system to hang on.
        WinPostMsg( hwndVertScroll, SBM_SETSCROLLBAR, MPFROMSHORT( pKShellData->usBaseLineOfVioBuf ), MPFROM2SHORT( 0, pKShellData->usBaseLineOfVioBuf ));
        WinPostMsg( hwndVertScroll, SBM_SETTHUMBSIZE, MPFROM2SHORT( m_vmi.row, pKShellData->usBaseLineOfVioBuf + m_vmi.row ), 0 );
    }
}

static VOID moveBaseLineOfVioBufTo( HWND hwnd, SHORT sTo )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );
    HWND        hwndVertScroll = WinWindowFromID( WinQueryWindow( hwnd, QW_PARENT ), FID_VERTSCROLL );

    pKShellData->usBaseLineOfVioBuf = sTo;
    if( pKShellData->ulKShellMode == KSM_NORMAL )
    {
        // use WinPostMsg() instead of WinSendMsg() because the latter cause system to hang on.
        WinPostMsg( hwndVertScroll, SBM_SETSCROLLBAR, MPFROMSHORT( pKShellData->usBaseLineOfVioBuf ), MPFROM2SHORT( 0, pKShellData->usBaseLineOfVioBuf ));
        WinPostMsg( hwndVertScroll, SBM_SETTHUMBSIZE, MPFROM2SHORT( m_vmi.row, pKShellData->usBaseLineOfVioBuf + m_vmi.row ), 0 );
    }
}

static VOID setCursor( HWND hwnd, BOOL fCreate )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    WinShowCursor( hwnd, FALSE );
    WinDestroyCursor( hwnd );

    if(( pKShellData->ci.attr != ( USHORT )-1 ) &&
       ( pKShellData->ulKShellMode == KSM_NORMAL ) &&
       ( WinQueryFocus( HWND_DESKTOP ) == hwnd ) &&
       fCreate )
    {
        USHORT usCellHeight = m_vmi.vres / m_vmi.row;
        USHORT usStart = m_lCharHeight * ( pKShellData->ci.yStart + 1 ) / usCellHeight;
        USHORT usEnd = m_lCharHeight * ( pKShellData->ci.cEnd + 1 ) / usCellHeight;
        int x = pKShellData->x;
        int y = pKShellData->y;


        WinCreateCursor( hwnd, X_Vio2Win( x ),
                               ( m_vmi.row - y - 1 ) * m_lCharHeight +
                               ( m_lCharHeight - usEnd ),
                               GetCharWidth( x ),
                               usEnd - usStart + 1,
                               CURSOR_FLASH,
                               NULL );
        WinShowCursor( hwnd, TRUE );
    }
}

static VOID setAttr( HPS hps, UCHAR uchAttr )
{
    static int aiColorTable[ 16 ] = {
            CLR_BLACK,
            CLR_DARKBLUE,
            CLR_DARKGREEN,
            CLR_DARKCYAN,
            CLR_DARKRED,
            CLR_DARKPINK,
            CLR_BROWN,
            CLR_PALEGRAY,
            CLR_DARKGRAY,
            CLR_BLUE,
            CLR_GREEN,
            CLR_CYAN,
            CLR_RED,
            CLR_PINK,
            CLR_YELLOW,
            CLR_WHITE
    };

    ksSetColor( hps, aiColorTable[ uchAttr & 0x0F ]);
    ksSetBackColor( hps, aiColorTable[ ( uchAttr & 0xF0 ) >> 4 ]);
}

static VOID drawCharStringPosAt( HAB hab, PKSHELLDATA pKShellData, HPS hps, USHORT usAttr, PPOINTL pptl, int xStart, int count, PCH pchBase )
{
    PCHAR   pch;
    int     xEnd = xStart + count;
    int     x, x1;
    PLONG   alXInc;
    PLONG   palXInc;
    RECTL   rcl;
    POINTS  ptsStart, ptsEnd;
    RECTL   rclMarking;

    alXInc = alloca( sizeof( *alXInc ) * m_vmi.col );

    setAttr( hps, usAttr );
    if( isDBCSEnv())
    {
        // Ft2CharStringPosAt() expects indexes of incrment values are in characters not in bytes.
        for( x = x1 = xStart, pch = pchBase; x < xEnd; x++, x1++, pch++ )
        {
            alXInc[ x1 ] = m_alXInc[ x ];
            if( isDBCSLeadByte( *pch ))
            {
                alXInc[ x1 ] += m_alXInc[ x + 1 ];
                x++, pch++;
                if( !pKShellData->fFt2LibBug )
                {
                    x1++;
                    alXInc[ x1 ] = 0;
                }
            }
        }

        palXInc = &alXInc[ xStart ];
    }
    else
        palXInc = &GetCharWidth( xStart );

    // Points on xRight and yTop are included.
    rcl.xLeft = pptl->x;
    rcl.yBottom = pptl->y - m_lMaxDescender;
    rcl.xRight = rcl.xLeft + ( X_Vio2Win( xEnd ) - X_Vio2Win( xStart )) - 1;
    rcl.yTop = rcl.yBottom + m_lCharHeight - 1;
    ksCharStringPosAt( hps, pptl, &rcl, CHS_OPAQUE | CHS_VECTOR, count, pchBase, palXInc );

    if( pKShellData->ulKShellMode == KSM_MARKING && pKShellData->fUpdateInvertRect )
    {
        rclMarking.xLeft = min( pKShellData->ptsStart.x, pKShellData->ptsEnd.x );
        rclMarking.yBottom = max( pKShellData->ptsStart.y, pKShellData->ptsEnd.y );
        rclMarking.xRight = max( pKShellData->ptsStart.x, pKShellData->ptsEnd.x );
        rclMarking.yTop = min( pKShellData->ptsStart.y, pKShellData->ptsEnd.y );
        convertVio2Win( &rclMarking );

        WinIntersectRect( hab, &rclMarking, &rcl, &rclMarking );

        if( !WinIsRectEmpty( hab, &rclMarking ))
        {
            ptsStart.x = X_Win2Vio( rclMarking.xLeft );
            ptsStart.y = Y_Win2Vio( rclMarking.yTop - 1 );
            ptsEnd.x = X_Win2Vio( rclMarking.xRight - 1 );
            ptsEnd.y = Y_Win2Vio( rclMarking.yBottom );
            invertRect( hps, &ptsStart, &ptsEnd, NULL );
        }
    }
}

VOID setTitle( HWND hwnd )
{
    PKSHELLDATA pksd = WinQueryWindowPtr( hwnd, 0 );
    HWND hwndFrame = WinQueryWindow( hwnd, QW_PARENT );
    CHAR szTitle[ 80 + sizeof( pksd->szCwd ) + sizeof( pksd->szProcInfo )];
    HSWITCH hsw;
    SWCNTRL swc;

    snprintf( szTitle, sizeof( szTitle ), "%s%s %dx%d %s - %s",
              pksd->ulKShellMode == KSM_SCROLLBACK ? "Scroll Back Mode : " :
              pksd->ulKShellMode == KSM_MARKING ? "Marking Mode : " : "",
              BASE_TITLE, m_vmi.col, m_vmi.row, pksd->szProcInfo, pksd->szCwd );
    WinSetWindowText( WinWindowFromID( hwndFrame, FID_TITLEBAR ), szTitle );

    hsw = WinQuerySwitchHandle( hwndFrame, 0 );
    if( hsw && !WinQuerySwitchEntry( hsw, &swc ))
    {
        strncpy( swc.szSwtitle, szTitle, MAXNAMEL );
        swc.szSwtitle[ MAXNAMEL ] = '\0';
        WinChangeSwitchEntry( hsw, &swc );
    }
}

VOID updateWindow( HWND hwnd, PRECTL prcl )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    HPS     hps;
    SIZEF   sizef;
    int     xStart, yStart;
    int     xEnd, yEnd;
    RECTL   rcl;

    WinQueryWindowRect( hwnd, &rcl );

    if( !prcl )
        prcl = &rcl;

    if( WinIsRectEmpty( WinQueryAnchorBlock( hwnd ), prcl ))
        return;

    setCursor( hwnd, FALSE );

    hps = ksGetPS( hwnd );

    xStart = X_Win2Vio( prcl->xLeft );
    yStart = Y_Win2Vio( prcl->yTop - 1 );
    xEnd = X_Win2Vio( prcl->xRight - 1 );
    yEnd = Y_Win2Vio( prcl->yBottom );

    ksCreateLogFont( hps, NULL, 1L, &m_fat );

    ksSetCharSet( hps, 1L );

    sizef.cx = (( m_fxPointSize * m_lHoriFontRes / 72 ) + 0x10000L ) & -0x20000L; // nearest even size
    sizef.cy = m_fxPointSize * m_lVertFontRes / 72;

    ksSetCharBox( hps, &sizef );

    {
        int     x, y;
        int     xStart1;
        POINTL  ptl;
        PUSHORT pVioBufShell;
        PCH     pchBase, pch;
        USHORT  usAttr;
        USHORT  usLen;

        // clear right margins
        if( rcl.xRight >= X_Vio2Win( m_vmi.col ))
        {
            RECTL rect = rcl;

            rect.xLeft = X_Vio2Win( m_vmi.col );
            WinFillRect( hps, &rect, CLR_BLACK );
        }

        ptl.y = ( m_vmi.row - yStart - 1 ) * m_lCharHeight + m_lMaxDescender;

        // clear top margins
        if( yStart < 0 )
        {
            RECTL rect = rcl;

            rect.yBottom = ptl.y - m_lMaxDescender;
            rect.yTop = rect.yBottom + m_lCharHeight ;
            WinFillRect( hps, &rect, CLR_BLACK );

            yStart++;
            ptl.y -= m_lCharHeight;
        }

        for( y = yStart; y <= yEnd; y++ )
        {
            xStart1 = xStart;
            pVioBufShell = ( PUSHORT )getPtrOfUpdateBuf( pKShellData ) + y * m_vmi.col;
            if( isDBCSEnv())
            {

                for( x = 0; x < xStart1; x++, pVioBufShell++ )
                {
                    if( isDBCSLeadByte( LOUCHAR( *pVioBufShell )))
                    {
                        x++;
                        pVioBufShell++;
                    }
                }

                if( xStart1 < x ) // dbcs trail byte ?
                {
                    // to dbcs lead byte
                    xStart1--;
                    pVioBufShell -= 2;
                }
            }
            else
                pVioBufShell += xStart1;

            ptl.x = X_Vio2Win( xStart1 );

            pchBase = malloc(( xEnd - xStart1 + 1 ) + 1 + 1 ); // 1 for broken DBCS, 1 for null

            pch = pchBase;
            usAttr = HIUCHAR( *pVioBufShell );

            for( x = xStart1; x <= xEnd; x++ )
            {
                if( usAttr != HIUCHAR( *pVioBufShell ))
                {
                    usLen = pch - pchBase;
                    drawCharStringPosAt( WinQueryAnchorBlock( hwnd ), pKShellData,
                                         hps, usAttr, &ptl, x - usLen, usLen, pchBase );

                    ptl.x = X_Vio2Win( x );
                    pch = pchBase;
                    usAttr = HIUCHAR( *pVioBufShell );
                }

                if( isDBCSLeadByte( LOUCHAR( *pVioBufShell )))
                {
                    *pch++ = LOUCHAR( *pVioBufShell++ );
                    x++;
                }

                *pch = LOUCHAR( *pVioBufShell++ );
                if( *pch == 0 )
                    *pch = 0x20;
                pch++;
            }

            if( pch != pchBase )
                drawCharStringPosAt( WinQueryAnchorBlock( hwnd ), pKShellData,
                                     hps, usAttr, &ptl, xStart1, pch - pchBase, pchBase );

            free( pchBase );

            ptl.y -= m_lCharHeight;
        }
    }

    ksReleasePS( hps );

    setCursor( hwnd, TRUE );
}

static VOID scrollWindow( HWND hwnd, LONG lDx, LONG lDy, PRECTL prcl )
{
#if 1
    RECTL   rcl;

    WinScrollWindow( hwnd,
                     lDx,
                     lDy,
                     prcl,
                     prcl,
                     NULLHANDLE,
                     &rcl,
                     0 );

    updateWindow( hwnd, &rcl );
#else
    HPS     hps;
    POINTL  aptl[ 3 ];
    RECTL   rcl;

    if( !lDx && !lDy )
        return;

    if( !prcl )
    {
        prcl = &rcl;
        WinQueryWindowRect( hwnd, prcl );
    }

    // source
    aptl[ 2 ].x = prcl->xLeft;
    if( lDx < 0 )
        aptl[ 2 ].x -= lDx;

    aptl[ 2 ].y = prcl->yBottom;
    if( lDy < 0 )
        aptl[ 2 ].y -= lDy;

    // target
    aptl[ 0 ].x = prcl->xLeft;
    if( lDx > 0 )
        aptl[ 0 ].x += lDx;

    aptl[ 0 ].y = prcl->yBottom;
    if( lDy > 0 )
        aptl[ 0 ].y += lDy;

    aptl[ 1 ].x = prcl->xRight;
    if( lDx < 0 )
        aptl[ 1 ].x += lDx;

    aptl[ 1 ].y = prcl->yTop;
    if( lDy < 0 )
        aptl[ 1 ].y += lDy;

    hps = ksGetPS( hwnd );
    GpiBitBlt( hps, hps, 3, aptl, ROP_SRCCOPY, BBO_IGNORE );
    ksReleasePS( hps );

    if( lDx > 0 )
        prcl->xRight = prcl->xLeft + lDx;
    else if( lDx < 0 )
        prcl->xLeft = prcl->xRight + lDx;

    if( lDy > 0 )
        prcl->yTop = prcl->yBottom + lDy;
    else if( lDy < 0 )
        prcl->yBottom = prcl->yTop + lDy;

    updateWindow( hwnd, prcl );
#endif
}

VOID initScrollBackMode( HWND hwnd )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    pKShellData->pScrollBackBuf = malloc( pKShellData->ulBufSize );
    pKShellData->pbScrollBackCont = allocCont( KSHELL_SCROLLBACK_LINES + m_vmi.row );

    memcpy( pKShellData->pScrollBackBuf, pKShellData->pVioBuf, pKShellData->ulBufSize );
    memcpy( pKShellData->pbScrollBackCont, pKShellData->pbCont, ( KSHELL_SCROLLBACK_LINES + m_vmi.row ) / 8 + 1 );

    pKShellData->usBaseLineOfScrollBackBuf = pKShellData->usBaseLineOfVioBuf;
    pKShellData->usLastLineOfScrollBackBuf = pKShellData->usBaseLineOfVioBuf;
    setCursor( hwnd, FALSE );

    pKShellData->ulKShellMode = KSM_SCROLLBACK;
    setTitle(hwnd );
}

VOID doneScrollBackMode( HWND hwnd )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    freeCont( pKShellData->pbScrollBackCont );
    pKShellData->pbScrollBackCont = NULL;

    free( pKShellData->pScrollBackBuf );
    pKShellData->pScrollBackBuf = NULL;

    pKShellData->ulKShellMode = KSM_NORMAL;
    setTitle( hwnd );

    WinSendMsg( WinWindowFromID( WinQueryWindow( hwnd, QW_PARENT ), FID_VERTSCROLL ),
                SBM_SETPOS,
                MPFROMSHORT( pKShellData->usBaseLineOfVioBuf ),
                0 );

    setCursor( hwnd, TRUE );

    updateWindow( hwnd, NULL );
}

VOID initMarkingMode( HWND hwnd )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    setCursor( hwnd, FALSE );

    pKShellData->pMarkingBuf = malloc( m_vmi.row * m_vmi.col * VIO_CELLSIZE );
    memcpy( pKShellData->pMarkingBuf, getPtrOfUpdateBuf( pKShellData ), m_vmi.row * m_vmi.col * VIO_CELLSIZE );

    pKShellData->ulKShellModePrev = pKShellData->ulKShellMode;
    pKShellData->ulKShellMode = KSM_MARKING;
    pKShellData->fUpdateInvertRect = TRUE;
    setTitle( hwnd );
}

VOID doneMarkingMode( HWND hwnd )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    if( pKShellData->fMarking )
    {
        WinSetCapture( HWND_DESKTOP, NULLHANDLE );
        pKShellData->fMarking = FALSE;
    }

    free( pKShellData->pMarkingBuf );
    pKShellData->pMarkingBuf = NULL;

    pKShellData->ulKShellMode = pKShellData->ulKShellModePrev;
    pKShellData->fUpdateInvertRect = FALSE;
    setTitle( hwnd );

    setCursor( hwnd, TRUE );

    updateWindow( hwnd, NULL );
}

VOID invertRect( HPS hps, PPOINTS pptsStart, PPOINTS pptsEnd, PPOINTS pptsEndNew )
{
    RECTL   rcl;

    rcl.xLeft = min( pptsStart->x, pptsEnd->x );
    rcl.yBottom = max( pptsStart->y, pptsEnd->y );
    rcl.xRight = max( pptsStart->x, pptsEnd->x );
    rcl.yTop = min( pptsStart->y, pptsEnd->y );
    convertVio2Win( &rcl );

    if( pptsEndNew )
    {
        HRGN    hrgn, hrgnNew;
        RECTL   rclNew;
        RGNRECT rgnrc;

        rclNew.xLeft = min( pptsStart->x, pptsEndNew->x );
        rclNew.yBottom = max( pptsStart->y, pptsEndNew->y );
        rclNew.xRight = max( pptsStart->x, pptsEndNew->x );
        rclNew.yTop = min( pptsStart->y, pptsEndNew->y );
        convertVio2Win( &rclNew );

        hrgn = GpiCreateRegion( hps, 1, &rcl );
        hrgnNew = GpiCreateRegion( hps, 1, &rclNew );

        GpiCombineRegion( hps, hrgn, hrgn, hrgnNew, CRGN_XOR );

        rgnrc.ircStart = 1;
        //rgnrc.crc = 0;
        rgnrc.ulDirection = RECTDIR_LFRT_TOPBOT;
        GpiQueryRegionRects( hps, hrgn, NULL, &rgnrc, NULL );

        if( rgnrc.crcReturned > 0 )
        {
            PRECTL  prcl;
            int     i;

            prcl = malloc( sizeof( RECTL ) * rgnrc.crcReturned );

            rgnrc.crc = rgnrc.crcReturned;

            GpiQueryRegionRects( hps, hrgn, NULL, &rgnrc, prcl );

            for( i = 0; i < rgnrc.crcReturned; i++ )
                WinInvertRect( hps, &prcl[ i ]);

            free( prcl );
        }

        GpiDestroyRegion( hps, hrgn );
        GpiDestroyRegion( hps, hrgnNew );
    }
    else
        WinInvertRect( hps, &rcl );
}

VOID insertCBText( HWND hwnd, PSZ pszCBText )
{
            USHORT  fsFlags;
            UCHAR   uchRepeat;
            UCHAR   uchScan;
            USHORT  usCh;
            USHORT  usVk;

            for( ; *pszCBText; pszCBText++ )
            {
                fsFlags = KC_CHAR;
                uchRepeat = 0;
                uchScan = 0;
                usVk = 0;

                usCh = *pszCBText;

                if( *pszCBText == '\r' && ( pszCBText[ 1 ] == '\n' ))
                {
                    // for Enter-key
                    fsFlags = KC_SCANCODE | KC_CHAR | KC_VIRTUALKEY;
                    uchRepeat = 1;
                    uchScan = 0x1C;
                    usVk = VK_ENTER;

                    pszCBText++;
                }
                else if( isDBCSLeadByte( *pszCBText ))
                    usCh |= MAKEUSHORT( usCh, *++pszCBText );

                WinPostMsg( hwnd, WM_CHAR,
                            MPFROMSH2CH( fsFlags, uchRepeat, uchScan ),
                            MPFROM2SHORT( usCh, usVk ));
            }
}


VOID copyFromClipbrd( HWND hwnd )
{
    HAB hab = WinQueryAnchorBlock( hwnd );
    PSZ pszCBText;

    UconvObject uconv;                      // conversion object
    UniChar     suCodepage[ MAX_CP_SPEC ],  // conversion specifier
                *psuCBText;                 // pointer into psuClipText
    ULONG       ulBufLen;
    APIRET      rc;

    if( WinOpenClipbrd( hab ))
    {

// Paste as Unicode text if available...
        if (( psuCBText = (UniChar *) WinQueryClipbrdData( hab, m_cfUnicode )) != NULL )
        {
            // Create the conversion object
            UniMapCpToUcsCp( m_fat.usCodePage, suCodepage, MAX_CP_NAME );
            UniStrcat( suCodepage, (UniChar *) L"@map=cdra,path=no");

            if (( rc = UniCreateUconvObject( suCodepage, &uconv )) == ULS_SUCCESS )
            {
                // Convert to the current codepage
                ulBufLen = ( UniStrlen(psuCBText) * 4 ) + 1;
                pszCBText = (PSZ) calloc( ulBufLen, sizeof(CHAR) );
                if (( rc = UniStrFromUcs( uconv, pszCBText, psuCBText, ulBufLen )) == ULS_SUCCESS )
                {
                    // Output the converted text
                    insertCBText( hwnd, pszCBText );
                }
#if DEBUG
                else dprintf("Failed to convert Unicode clipboard text: UniStrFromUcs() = %08X\n", rc );
#endif
                UniFreeUconvObject( uconv );
                free( pszCBText );

            }
#if DEBUG
            else dprintf("Failed to convert Unicode clipboard text: UniCreateUconvObject() = %08X\n", rc );
#endif
        }
// Done pasting Unicode

        else if(( pszCBText = ( PSZ )WinQueryClipbrdData( hab, CF_TEXT )) != 0 )
        {
            insertCBText( hwnd, pszCBText );
        }

        WinCloseClipbrd( hab );
    }
}

VOID copyToClipbrd( HWND hwnd, BOOL fAll )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    HAB     hab = WinQueryAnchorBlock( hwnd );

    if( WinOpenClipbrd( hab ))
    {
        int     xStart, yStart;
        int     xEnd, yEnd;
        int     x, y;
        int     xStart1;
        PUSHORT pVioBufShell;
        PCH     pchBase, pch;

        UconvObject uconv;                      // UCS-2 conversion object
        UniChar     suCodepage[ MAX_CP_SPEC ],  // conversion specifier
                    *psuCopyText,               // Unicode text to be copied
                    *psuShareMem,               // Unicode text in clipboard
                    *psuOffset;                 // pointer into psuCopyText
        PSZ         pszCopyText,                // plain text to be converted
                    pszOffset;                  // pointer into pszCopyText
        ULONG       ulBufLen;                   // length of copied string
        APIRET      rc;
        size_t      stIn,
                    stOut,
                    stSub;

        WinEmptyClipbrd( hab );

        if( fAll )
        {
            xStart = 0;
            yStart = 0;
            xEnd = m_vmi.col - 1;
            yEnd = m_vmi.row - 1;
        }
        else
        {
            xStart = min( pKShellData->ptsStart.x, pKShellData->ptsEnd.x );
            yStart = min( pKShellData->ptsStart.y, pKShellData->ptsEnd.y );
            xEnd = max( pKShellData->ptsStart.x, pKShellData->ptsEnd.x );
            yEnd = max(  pKShellData->ptsStart.y, pKShellData->ptsEnd.y );
        }

        DosAllocSharedMem(( PPVOID )&pchBase, NULL,
                          (( xEnd - xStart + 1 ) + 2 ) * ( yEnd - yStart + 1 ) + 1, // 2 for '\r' and '\n', 1 for null
                          fALLOCSHR );

        pch = pchBase;

        for( y = yStart; y <= yEnd; y++ )
        {
            xStart1 = xStart;
            pVioBufShell = ( PUSHORT )getPtrOfUpdateBuf( pKShellData ) + y * m_vmi.col;
            if( isDBCSEnv())
            {
                for( x = 0; x < xStart1; x++, pVioBufShell++ )
                {
                    if( isDBCSLeadByte( LOUCHAR( *pVioBufShell )))
                    {
                        x++;
                        pVioBufShell++;
                    }
                }

                if( xStart1 < x ) // dbcs trail byte ?
                {
                    *pch++ = 0x20;
                    xStart1 = x;
                }
            }
            else
                pVioBufShell += xStart1;

            for( x = xStart1; x <= xEnd; x++ )
            {
                if( isDBCSLeadByte( LOUCHAR( *pVioBufShell )))
                {
                    if( x < xEnd )
                        *pch++ = LOUCHAR( *pVioBufShell++ );
                    else
                    {
                        *pch++ = 0x20;
                        break;
                    }

                    x++;
                }

                *pch = LOUCHAR( *pVioBufShell++ );
                if( *pch == 0 )
                    *pch = 0x20;
                pch++;
            }

            // remove last contiguous spaces.
            for( ; pch > pchBase && *( pch - 1 ) == 0x20; pch-- );

            if( yStart != yEnd )
            {
                *pch++ = '\r';
                *pch++ = '\n';
            }
        }

        *pch = '\0';

        WinEmptyClipbrd( hab );

        ulBufLen = strlen( pchBase ) + 1;
        pszCopyText = (PSZ) calloc( ulBufLen, sizeof(CHAR) );
        strncpy( pszCopyText, pchBase, ulBufLen - 1 );

        WinSetClipbrdData( hab, ( ULONG )pchBase, CF_TEXT, CFI_POINTER );

// Now copy as "text/unicode" (UCS-2)
        if ( pszCopyText )
        {
            UniMapCpToUcsCp( m_fat.usCodePage, suCodepage, MAX_CP_NAME );
            UniStrcat( suCodepage, (UniChar *) L"@map=cdra,path=no");
            if (( rc = UniCreateUconvObject( suCodepage, &uconv )) == ULS_SUCCESS )
            {
                // Convert string to Unicode
                if (( psuCopyText = (UniChar *) calloc( ulBufLen, sizeof(UniChar) )) != NULL ) {
                    pszOffset = pszCopyText;
                    psuOffset = psuCopyText;
                    stIn  = ulBufLen - 1;
                    stOut = ulBufLen - 1;
                    stSub = 0;
                    if (( rc = UniUconvToUcs( uconv, (PPVOID) &pszOffset, &stIn, &psuOffset, &stOut, &stSub )) == ULS_SUCCESS )
                    {
                        // (CP850 erroneously maps U+0131 to the euro sign)
                        if ( m_fat.usCodePage == 850 )
                            while (( psuOffset = UniStrchr( psuCopyText, 0x0131 )) != NULL ) *psuOffset = 0xFFFD;

                        // Place the UCS-2 string on the clipboard as "text/unicode"
                        rc = DosAllocSharedMem( (PVOID) &psuShareMem, NULL, ulBufLen,
                                                PAG_WRITE | PAG_COMMIT | OBJ_GIVEABLE );
                        if ( rc == 0 ) {
                            UniStrncpy( psuShareMem, psuCopyText, ulBufLen - 1 );
                            if ( !WinSetClipbrdData( hab, (ULONG) psuShareMem, m_cfUnicode, CFI_POINTER )) {
#ifdef DEBUG
                                dprintf("[copyToClipbrd] Failed to copy Unicode text: error %08X from WinSetClipbrdData().\n",  WinGetLastError(hab) );
#endif
                            }
                        }
                    }
#ifdef DEBUG
                    else dprintf("[copyToClipbrd] Failed to convert text: UniStrToUcs() = %08X.\n", rc );
#endif
                    free( psuCopyText );
                }
                UniFreeUconvObject( uconv );
            }
#if DEBUG
            else dprintf("[copyToClipbrd] Failed to created conversion object %ls: UniCreateUconvObject() = %08X.\n", suCodepage, rc );
#endif
            free ( pszCopyText );
        }
// Done copying UCS-2

        WinCloseClipbrd( hab );
    }
}

VOID setFontMode( VOID )
{
    if( m_fUseFt2Lib )
    {
        if( m_lFt2LibLoadState == STATE_UNKNOWN )
        {
            if( loadFt2Lib())
            {
                m_lFt2LibLoadState = STATE_LOADED;

                ksEnableFontEngine = getFt2EnableFontEngine();
            }
            else
                m_lFt2LibLoadState = STATE_FAILED;
        }

        if( m_lFt2LibLoadState == STATE_LOADED )
        {
            ksEnableFontEngine( TRUE );

            ksSetColor              = getFt2SetColor();
            ksSetBackColor          = getFt2SetBackColor();
            ksCharStringPosAt       = getFt2CharStringPosAt();
            ksQueryCharStringPosAt  = getFt2QueryCharStringPosAt();
            ksCreateLogFont         = getFt2CreateLogFont();
            ksSetCharSet            = getFt2SetCharSet();
            ksSetCharBox            = getFt2SetCharBox();
            ksQueryFontMetrics      = getFt2QueryFontMetrics();
            ksBeginPaint            = getFt2BeginPaint();
            ksEndPaint              = getFt2EndPaint();
            ksGetPS                 = getFt2GetPS();
            ksGetScreenPS           = getFt2GetScreenPS();
            ksReleasePS             = getFt2ReleasePS();

            return;
        }
    }

    if( m_lFt2LibLoadState == STATE_LOADED )
        ksEnableFontEngine( FALSE );

    ksSetColor              = GpiSetColor;
    ksSetBackColor          = GpiSetBackColor;
    ksCharStringPosAt       = GpiCharStringPosAt;
    ksQueryCharStringPosAt  = GpiQueryCharStringPosAt;
    ksCreateLogFont         = GpiCreateLogFont;
    ksSetCharSet            = GpiSetCharSet;
    ksSetCharBox            = GpiSetCharBox;
    ksQueryFontMetrics      = GpiQueryFontMetrics;
    ksBeginPaint            = WinBeginPaint;
    ksEndPaint              = WinEndPaint;
    ksGetPS                 = WinGetPS;
    ksGetScreenPS           = WinGetScreenPS;
    ksReleasePS             = WinReleasePS;
}

static VOID resize( HWND hwnd, ULONG ulMode, LONG rows, LONG cols )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    int x, y;
    int xEnd, yEnd;
    int xNew, yNew;
    int yEndNew;
    int xCur, yCur;
    int xCurNew, yCurNew;
    int cells;
    int lines;

    USHORT usBaseLine, usBaseLineNew = ( USHORT )-1;

    PVOID   pVioBuf, pVioBufNew;
    PUSHORT pus, pusNew;
    PBYTE   pbCont, pbContNew;

    yEnd = KSHELL_SCROLLBACK_LINES + m_vmi.row;
    lines = yEnd * (( m_vmi.col + cols - 1 ) / cols );
    pVioBufNew = calloc( lines * cols, VIO_CELLSIZE );
    pbContNew = allocCont( lines );

    xNew = 0;
    yNew = 0;

    xCur = pKShellData->x;
    yCur = pKShellData->usBaseLineOfVioBuf + pKShellData->y;

    xCurNew = -1;
    yCurNew = -1;

    if( ulMode == KSM_NORMAL )
    {
        usBaseLine = pKShellData->usBaseLineOfVioBuf;
        pVioBuf = pKShellData->pVioBuf;
        pbCont = pKShellData->pbCont;
    }
    else
    {
        usBaseLine = pKShellData->usBaseLineOfScrollBackBuf;
        pVioBuf = pKShellData->pScrollBackBuf;
        pbCont = pKShellData->pbScrollBackCont;
    }

    for( y = 0; y < yEnd; y++ )
    {
        pus = ( PUSHORT )pVioBuf + y * m_vmi.col;

        // find a line end
        for( xEnd = m_vmi.col; xEnd > 0; xEnd-- )
        {
            if( LOUCHAR( pus[ xEnd - 1 ]) != 0x00 )
                break;
        }

        // convert 0x00 to 0x20 before xEnd for the cases which wrote to the screen with VioWrtXXX() and/or ANSI
        for( x = 0; x < xEnd; x++ )
        {
            if( LOUCHAR( pus[ x ]) == 0x00 )
                *( PCH )&pus[ x ] = 0x20;
        }

        // find a new cursor pos
        if( ulMode == KSM_NORMAL && y == yCur )
        {
            if( xEnd <= xCur )
                xEnd = xCur + 1;    // include the cursor position

            xCurNew = xNew + xCur;
            yCurNew = yNew + xCurNew / cols;
            xCurNew = xCurNew % cols;
        }

        x = 0;

        do
        {
            pus = ( PUSHORT )pVioBuf + y * m_vmi.col + x;
            pusNew = ( PUSHORT )pVioBufNew + yNew * cols + xNew;

            cells = min( xEnd - x, cols - xNew );
            memcpy( pusNew, pus, cells * VIO_CELLSIZE );

            if( usBaseLineNew == ( USHORT )-1 && y == usBaseLine )
                usBaseLineNew = yNew;

            x += cells;
            if( x == xEnd )
            {
                if( !isCont( pbCont, y ))
                {
                    // copy remaining attrs
                    memcpy( pusNew + cells, pus + cells, min( cols - xNew - cells, m_vmi.col - x ) * VIO_CELLSIZE );

                    xNew = 0;
                    yNew++;

                    break;
                }
            }

            xNew += cells;
            if( xNew == cols )
            {
                setCont( pbContNew, yNew );

                xNew = 0;
                yNew++;
            }
        } while( x < xEnd );
    }

    yEndNew = yNew;
    if( xNew > 0 )
        yEndNew++;

    if( ulMode == KSM_NORMAL )
    {
        int yCur1 = yCur;
        int yCurNew1 = yCurNew;

        while( yCur1 > 0 && isCont( pbCont, yCur1 - 1 ))
            yCur1--;

        while( yCurNew1 > 0 && isCont( pbContNew, yCurNew1 - 1 ))
            yCurNew1--;

        if( yCurNew1 >= yCur1 - usBaseLine )
            usBaseLineNew = yCurNew1 - ( yCur1 - usBaseLine );

        if(yCurNew - usBaseLineNew >= rows )
            usBaseLineNew = yCurNew - rows + 1;
    }

    if( usBaseLineNew > KSHELL_SCROLLBACK_LINES )
    {
        yNew = usBaseLineNew - KSHELL_SCROLLBACK_LINES;
        yCurNew -= yNew;
        usBaseLineNew = KSHELL_SCROLLBACK_LINES;
    }
    else
        yNew = 0;

    if( usBaseLineNew + m_vmi.row > KSHELL_SCROLLBACK_LINES + rows )
    {
        int d = ( usBaseLineNew + m_vmi.row ) - ( KSHELL_SCROLLBACK_LINES + rows );

        yNew += d;
        yCurNew -= d;
        usBaseLineNew -= d;
    }

    lines = KSHELL_SCROLLBACK_LINES + rows;

    freeCont( pbCont );
    free( pVioBuf );

    pVioBuf = calloc( lines * cols, VIO_CELLSIZE );
    pbCont = allocCont( lines );

    memcpy( pVioBuf, ( PUSHORT )pVioBufNew + yNew * cols, min( lines, KSHELL_SCROLLBACK_LINES + m_vmi.row ) * cols * VIO_CELLSIZE );

    for( y = 0; y < KSHELL_SCROLLBACK_LINES + rows && yNew < yEndNew; y++, yNew++ )
    {
        if( isCont( pbContNew, yNew ))
            setCont( pbCont, y );
    }

    freeCont( pbContNew );
    free( pVioBufNew );

    pKShellData->ulBufSize = lines * cols * VIO_CELLSIZE;

    if( ulMode == KSM_NORMAL )
    {
        pKShellData->x = xCurNew;
        pKShellData->y = yCurNew - usBaseLineNew;
        pKShellData->usBaseLineOfVioBuf = usBaseLineNew;
        pKShellData->pVioBuf = pVioBuf;
        pKShellData->pbCont = pbCont;
    }
    else
    {
        pKShellData->usBaseLineOfScrollBackBuf = usBaseLineNew;
        pKShellData->pScrollBackBuf = pVioBuf;
        pKShellData->pbScrollBackCont = pbCont;
    }
}

MRESULT EXPENTRY frameWndProc( HWND hwnd, ULONG msg, MPARAM mp1, MPARAM mp2 )
{
    switch( msg )
    {
        case WM_TRACKFRAME:
            WinSetWindowULong( hwnd, QWL_USER, SHORT1FROMMP( mp1 ));
            break;

        case WM_ADJUSTWINDOWPOS:
        {
            PSWP pswp = PVOIDFROMMP( mp1 );
            MRESULT mr = 0;

            if( pswp->fl & ( SWP_MAXIMIZE | SWP_MINIMIZE ))
                break;

            if( pswp->fl & SWP_RESTORE )
                mr = m_pfnOldFrameWndProc( hwnd, msg, mp1, mp2 );

            if( pswp->fl & SWP_SIZE )
            {
                RECTL rcl;
                LONG cx, cy;
                LONG rows, cols;
                ULONG fs = WinQueryWindowULong( hwnd, QWL_USER );

                rcl.xLeft = pswp->x;
                rcl.yBottom = pswp->y;
                rcl.xRight = pswp->x + pswp->cx;
                rcl.yTop = pswp->y + pswp->cy;
                WinCalcFrameRect( hwnd, &rcl, TRUE );

                cx = rcl.xRight - rcl.xLeft;
                cy = rcl.yTop - rcl.yBottom;

                cols = cx / m_fat.lAveCharWidth;
                if( cols < MIN_COLS )
                    cols = MIN_COLS;

                rows = cy / m_lCharHeight;
                if( rows < MIN_ROWS )
                    rows = MIN_ROWS;

                cx = cols * m_fat.lAveCharWidth;
                cy = rows * m_lCharHeight;

                if( fs & TF_LEFT )
                    rcl.xLeft = rcl.xRight - cx;
                else
                    rcl.xRight = rcl.xLeft + cx;

                if( fs & TF_BOTTOM )
                    rcl.yBottom = rcl.yTop - cy;
                else
                    rcl.yTop = rcl.yBottom + cy;

                WinCalcFrameRect( hwnd, &rcl, FALSE );

                if( fs & ( TF_LEFT | TF_BOTTOM ))
                {
                    pswp->fl |= SWP_MOVE;
                    pswp->x = rcl.xLeft;
                    pswp->y = rcl.yBottom;
                }
                pswp->cx = rcl.xRight - rcl.xLeft;
                pswp->cy = rcl.yTop - rcl.yBottom;
            }

            if( pswp->fl & SWP_RESTORE )
                return mr;

            break;
        }
    }

    return m_pfnOldFrameWndProc( hwnd, msg, mp1, mp2 );
}

MRESULT EXPENTRY windowProc( HWND hwnd, ULONG msg, MPARAM mp1, MPARAM mp2 )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    switch( msg )
    {
        case WM_CREATE :
        {
            PUSHORT pVioBuf;
            int     cells;
            int     i;

            pKShellData = ( PKSHELLDATA )malloc( sizeof( KSHELLDATA ));
            memset( pKShellData, 0, sizeof( KSHELLDATA ));

            // until CWD is reported by the shell
            strcpy( pKShellData->szCwd, m_szStartDir );
            // until proc info is reported by viosub.dll
            strcpy( pKShellData->szProcInfo, "[0] KShell");

            WinSetWindowPtr( hwnd, 0, pKShellData );

            pKShellData->ulBufSize = ( KSHELL_SCROLLBACK_LINES + m_vmi.row ) * m_vmi.col * VIO_CELLSIZE;

            pKShellData->pVioBuf = malloc( pKShellData->ulBufSize );

            pVioBuf = pKShellData->pVioBuf;
            cells = pKShellData->ulBufSize / VIO_CELLSIZE;
            for( i = 0; i < cells; i++ )
                *pVioBuf++ = 0x0700;

            if( callVioDmn( MSG_CURINFO ))
            {
                WinPostMsg( hwnd, WM_QUIT, 0, 0 );
                return 0;
            }

            memcpy( pKShellData, m_pVioBuf, VIO_CISIZE );

            pKShellData->hwndPopup = WinLoadMenu( hwnd, NULLHANDLE, ID_POPUP );

            pKShellData->lFgColor = 7;
            pKShellData->lBgColor = 0;
            pKShellData->usSavedX = 0;
            pKShellData->usSavedY = 0;
            pKShellData->fAnsiEnabled = TRUE;

            pKShellData->pbCont = allocCont( KSHELL_SCROLLBACK_LINES + m_vmi.row );

            setTitle( hwnd );
            return 0;
        }

        case WM_DESTROY :
        {
            DosFreeMem( pKShellData->pLVB );
            freeCont( pKShellData->pbCont );
            free( pKShellData->pVioBuf );
            free( pKShellData );

            WinSetWindowPtr( hwnd, 0, NULL );

            return 0;
        }

        case WM_CLOSE :
            WinPostMsg( hwnd, WM_QUIT, 0, 0 );

            return 0;

        case WM_SETFOCUS :
            setCursor( hwnd, ( BOOL )mp2 );
            break;
#if 0
        case WM_ERASEBACKGROUND :
        {
            RECTL   rcl;

            memcpy( &rcl, ( void * )mp2, sizeof( RECTL ));
            WinMapWindowPoints( WinQueryWindow( hwnd, QW_PARENT ), hwnd, ( PPOINTL )&rcl, 2 );
            //WinInvalidateRect( hwnd, &rcl, FALSE );
            updateWindow( hwnd, &rcl );
            return 0;
        }
#endif
        case WM_PAINT :
        {
            HPS     hps;
            RECTL   rcl;

            hps = ksBeginPaint( hwnd, NULLHANDLE, &rcl );
            ksEndPaint( hps );

            updateWindow( hwnd, &rcl );

            return 0;
        }

        case WM_TRANSLATEACCEL :
        {
            PQMSG pQmsg = ( PQMSG )mp1;

            if( pQmsg->msg == WM_CHAR )
                return 0;

            break;
        }

        case WM_CHAR :
        {
            USHORT  fsFlags = SHORT1FROMMP( mp1 );
            UCHAR   uchScan = CHAR4FROMMP( mp1 );
            USHORT  usCh = SHORT1FROMMP( mp2 );
            USHORT  usVk = SHORT2FROMMP( mp2 );
            BOOL    fCtrlShift = ( fsFlags & ( KC_CTRL | KC_ALT | KC_SHIFT )) == ( KC_CTRL | KC_SHIFT );
            PMPARAM pmp;
            BYTE    abKbdState[ 256 ];
            BYTE    abPhysKbdState[ 256 ];

            // Ctrl+Shift+N
            if( fCtrlShift && ( usCh == 'N' || usCh == 'n' || (( fsFlags & KC_SCANCODE ) && uchScan == 0x31 )))
            {
                if( !( fsFlags & KC_KEYUP ))
                {
                    PPIB ppib;
                    CHAR szError[ CCHMAXPATH ];
                    RESULTCODES result;

                    // start a new KShell in CWD of the shell
                    if( !DosSetDefaultDisk( toupper( pKShellData->szCwd[ 0 ]) - 'A' + 1 ))
                        DosSetCurrentDir( pKShellData->szCwd );

                    DosGetInfoBlocks( NULL, &ppib );
                    DosExecPgm( szError, sizeof( szError ), EXEC_ASYNCRESULT,
                                ppib->pib_pchcmd, ppib->pib_pchenv, &result,
                                m_szKShellExe );

                    // do not occupy CWD of the shell
                    releaseCurDirs();
                }

                return MRFROMLONG( TRUE );
            }

            // Ctrl+Shift+Insert, V
            if( fCtrlShift &&
               ((( fsFlags & KC_VIRTUALKEY ) && usVk == VK_INSERT ) ||
                ( usCh == 'V' || usCh == 'v' || (( fsFlags & KC_SCANCODE ) && uchScan == 0x2F ))))
            {
                if( !( fsFlags & KC_KEYUP ))
                {
                    if( pKShellData->ulKShellMode == KSM_MARKING )
                        doneMarkingMode( hwnd );

                    // do not use 'else if' because switching back from marking mode to scroll-back mode is possible
                    if( pKShellData->ulKShellMode == KSM_SCROLLBACK )
                        doneScrollBackMode( hwnd );

                    WinSendMsg( hwnd, WM_COMMAND, MPFROMSHORT( IDM_PASTE ), 0 );
                }

                return MRFROMLONG( TRUE );
            }

            if( pKShellData->ulKShellMode == KSM_MARKING )
            {
                if(!( fsFlags & KC_KEYUP ) &&
                   !( fsFlags & ( KC_ALT | KC_CTRL | KC_SHIFT )) &&
                    ( fsFlags & KC_VIRTUALKEY))

                {
                    switch( usVk )
                    {
                        case VK_NEWLINE :
                            copyToClipbrd( hwnd, FALSE );

                        case VK_ESC :
                            doneMarkingMode( hwnd );
                            break;
                    }
                }

                return MRFROMLONG( TRUE );
            }

            // scroll-back keys: Ctrl+Shift+Up, Down, PgUp, PgDn
            if( fCtrlShift && ( fsFlags & ( KC_VIRTUALKEY | KC_SCANCODE )))
            {
                USHORT usCmd = 0;

                // workaround for some keyboards which do not recognize PgUp/PgDn as virtual keys
                if( fsFlags & KC_SCANCODE )
                {
                    switch( uchScan )
                    {
                        case 0x48:  // PAD Up
                        case 0x61:  // Up
                            fsFlags |= KC_VIRTUALKEY;
                            usVk = VK_UP;
                            break;

                        case 0x50:  // PAD Down
                        case 0x66:  //
                            fsFlags |= KC_VIRTUALKEY;
                            usVk = VK_DOWN;
                            break;

                        case 0x49:  // PAD PgUp
                        case 0x62:  // PgUp
                            fsFlags |= KC_VIRTUALKEY;
                            usVk = VK_PAGEUP;
                            break;

                        case 0x51:  // PAD PgDn
                        case 0x67:  // PgDn
                        case 0x95:  // DBCS IME: Alt + PgDn, Ctrl + Shift + PgDn
                        case 0x96:  // DBCS IME: Shift + PgDn
                            fsFlags |= KC_VIRTUALKEY;
                            usVk = VK_PAGEDOWN;
                            break;
                    }
                }

                if( fsFlags & KC_VIRTUALKEY )
                {
                    switch( usVk )
                    {
                        case VK_UP:
                            usCmd = SB_LINEUP;
                            break;

                        case VK_DOWN:
                            usCmd = SB_LINEDOWN;
                            break;

                        case VK_PAGEUP:
                            usCmd = SB_PAGEUP;
                            break;

                        case VK_PAGEDOWN:
                            usCmd = SB_PAGEDOWN;
                            break;
                    }
                }

                if( usCmd != 0 )
                {
                    if( !( fsFlags & KC_KEYUP ))
                        WinPostMsg( hwnd, WM_VSCROLL, MPFROMLONG( FID_VERTSCROLL ), MPFROM2SHORT( 0, usCmd ));

                    return MRFROMLONG( TRUE );
                }
            }

            if(( fsFlags & KC_VIRTUALKEY ) &&
               ( usVk >= 0x80 ) &&              // 0x80 for VK_DBE_FIRST
               ( usVk <= 0xFF ))                // 0xFF for VK_DBE_LAST
                return MRFROMLONG( TRUE );

            if(( pKShellData->ulKShellMode == KSM_SCROLLBACK ) &&
               !( fsFlags & KC_KEYUP ) &&
               !(( fsFlags & KC_VIRTUALKEY ) &&
                 ( usVk == VK_CTRL || usVk == VK_ALT || usVk == VK_SHIFT )))
                doneScrollBackMode( hwnd );

            WinSetKeyboardStateTable( HWND_DESKTOP, abKbdState, FALSE );

            memset( abPhysKbdState, 0, sizeof( abPhysKbdState ));

            if( WinGetPhysKeyState( HWND_DESKTOP, PM_SC_LSHIFT ) & 0x8000 )
                abPhysKbdState[ PM_SC_LSHIFT ] = 0x80;

            if( WinGetPhysKeyState( HWND_DESKTOP, PM_SC_RSHIFT ) & 0x8000 )
                abPhysKbdState[ PM_SC_RSHIFT ] = 0x80;

            if( WinGetPhysKeyState( HWND_DESKTOP, PM_SC_LCTRL ) & 0x8000 )
                abPhysKbdState[ PM_SC_LCTRL ] = 0x80;

            if( WinGetPhysKeyState( HWND_DESKTOP, PM_SC_LALT ) & 0x8000 )
                abPhysKbdState[ PM_SC_LALT ] = 0x80;

            if( WinGetPhysKeyState( HWND_DESKTOP, PM_SC_RCTRL ) & 0x8000 )
                abPhysKbdState[ PM_SC_RCTRL ] = 0x80;

            if( WinGetPhysKeyState( HWND_DESKTOP, PM_SC_RALT ) & 0x8000 )
                abPhysKbdState[ PM_SC_RALT ] = 0x80;

            pmp = ( PMPARAM )m_pVioBuf;
            *pmp++ = mp1;
            *pmp++ = mp2;
            memcpy( pmp, abKbdState, sizeof( abKbdState ));
            memcpy((( PBYTE )pmp ) + sizeof( abKbdState ), abPhysKbdState, sizeof( abPhysKbdState ));

            if( callVioDmn( MSG_CHAR ))
                WinPostMsg( hwnd, WM_QUIT, 0, 0 );

            return MRFROMLONG( TRUE );
        }

        case WM_QUERYCONVERTPOS :
        {
            PRECTL  pCursorPos = ( PRECTL )mp1;

            pCursorPos->xRight = pCursorPos->xLeft = pKShellData->x;
            pCursorPos->yTop = pCursorPos->yBottom = pKShellData->y;

            convertVio2Win( pCursorPos );

            return MRFROMLONG( QCP_CONVERT );
        }

        case WM_COMMAND :
            switch( SHORT1FROMMP( mp1 ))
            {
                case IDM_CODEPAGE :
                {
                    HWND    hwndDlg;

                    hwndDlg = WinLoadDlg( HWND_DESKTOP, hwnd, WinDefDlgProc, NULLHANDLE, IDD_CODEPAGE, NULL );
                    if( hwndDlg )
                    {
                        HWND    hwndEF = WinWindowFromID( hwndDlg, IDEF_CODEPAGE );
                        CHAR    szCP[ 10 ];
                        ULONG   ulReply;

                        _itoa( m_fat.usCodePage, szCP, 10 );
                        WinSetWindowText( hwndEF, szCP );
                        WinSendMsg( hwndEF, EM_SETSEL, MPFROM2SHORT( 0, -1 ), 0 );

                        ulReply = WinProcessDlg( hwndDlg );

                        if( ulReply == DID_OK )
                        {

                            WinQueryWindowText( hwndEF, sizeof( szCP ), szCP );
                            m_fat.usCodePage = atoi( szCP );
                            initDBCSEnv( m_fat.usCodePage );

                            PrfWriteProfileString( HINI_USERPROFILE, PRF_APP, PRF_KEY_CP, szCP );

                            //WinInvalidateRect( hwnd, NULL, FALSE );
                            updateWindow( hwnd, NULL );
                        }

                        WinDestroyWindow( hwndDlg );
                    }

                    return 0;
                }

                case IDM_FONT :
                {
                    static FONTDLG fd;

                    HPS    hps;
                    HWND   hwndFontDlg;

                    memset( &fd, 0, sizeof( FONTDLG ));

                    hps = ksGetPS( hwnd );

                    fd.cbSize = sizeof(FONTDLG);
                    fd.hpsScreen = hps;

                    fd.pszFamilyname = m_fat.szFacename;
                    fd.usFamilyBufLen = sizeof( m_fat.szFacename );

                    fd.fxPointSize = m_fxPointSize;
                    fd.fl = FNTS_HELPBUTTON | FNTS_CENTER |
                            FNTS_FIXEDWIDTHONLY | FNTS_INITFROMFATTRS;
                    fd.clrFore = SYSCLR_WINDOWTEXT;
                    fd.clrBack = SYSCLR_WINDOW;

                    memcpy( &fd.fAttrs, &m_fat, sizeof( FATTRS ));

                    hwndFontDlg = WinFontDlg( HWND_DESKTOP, hwnd, &fd );

                    if( hwndFontDlg &&( fd.lReturn == DID_OK ))
                    {
                        CHAR    szNum[ 10 ];

                        memcpy( &m_fat, &fd.fAttrs, sizeof( FATTRS ));
                        m_fat.usCodePage = PrfQueryProfileInt( HINI_USERPROFILE, PRF_APP, PRF_KEY_CP, DEFAULT_CODEPAGE );

                        m_fxPointSize = fd.fxPointSize;

                        PrfWriteProfileString( HINI_USERPROFILE, PRF_APP, PRF_KEY_FONT, m_fat.szFacename );

                        _itoa( FIXEDINT( m_fxPointSize ), szNum, 10 );
                        PrfWriteProfileString( HINI_USERPROFILE, PRF_APP, PRF_KEY_SIZE, szNum );

                        _ltoa( m_fat.lMaxBaselineExt , szNum, 10 );
                        PrfWriteProfileString( HINI_USERPROFILE, PRF_APP, PRF_KEY_HEIGHT, szNum );

                        _ltoa( m_fat.lAveCharWidth, szNum, 10 );
                        PrfWriteProfileString( HINI_USERPROFILE, PRF_APP, PRF_KEY_WIDTH, szNum );

                        initFrame( WinQueryWindow( hwnd, QW_PARENT ));
                        //WinInvalidateRect( hwnd, NULL, FALSE );
                        //setCursor( hwnd, TRUE );
                        updateWindow( hwnd, NULL );
                    }

                    ksReleasePS( hps );

                    return 0;
                }

                case IDM_COPY :
                case IDM_COPYALL :
                    copyToClipbrd( hwnd, SHORT1FROMMP( mp1 ) == IDM_COPYALL  );
                    if( pKShellData->ulKShellMode == KSM_MARKING ) // 'Copy All' can be called not in Marking Mode
                        doneMarkingMode( hwnd );
                    return 0;

                case IDM_PASTE :
                    copyFromClipbrd( hwnd );
                    return 0;

                case IDM_FT2LIB :
                {
                    CHAR    szNum[ 10 ];

                    m_fUseFt2Lib = !m_fUseFt2Lib;

                    _ltoa( m_fUseFt2Lib, szNum, 10 );
                    PrfWriteProfileString( HINI_USERPROFILE, PRF_APP, PRF_KEY_FT2LIB, szNum );

                    initFrame( WinQueryWindow( hwnd, QW_PARENT ));
                    updateWindow( hwnd, NULL );

                    return 0;
                }
            }

        case WM_VSCROLL :
        {
            SHORT   sSlider = SHORT1FROMMP( mp2 );
            USHORT  uscmd = SHORT2FROMMP( mp2 );

            if( pKShellData->ulKShellMode == KSM_MARKING )
                return 0;

            switch( uscmd )
            {
                case SB_LINEUP :
                    if( pKShellData->usBaseLineOfVioBuf > 0 )
                    {
                        if( pKShellData->ulKShellMode == KSM_NORMAL )
                            initScrollBackMode( hwnd );

                        if( pKShellData->usBaseLineOfScrollBackBuf > 0 )
                        {
                            pKShellData->usBaseLineOfScrollBackBuf--;
                            WinSendMsg( WinWindowFromID( WinQueryWindow( hwnd, QW_PARENT ), FID_VERTSCROLL ),
                                        SBM_SETPOS,
                                        MPFROMSHORT( pKShellData->usBaseLineOfScrollBackBuf ),
                                        0);

                            scrollWindow( hwnd, 0, -m_lCharHeight, NULL );
                        }
                    }
                    break;

                case SB_LINEDOWN :
                    if( pKShellData->ulKShellMode == KSM_SCROLLBACK )
                    {
                        if( pKShellData->usBaseLineOfScrollBackBuf + 1 == pKShellData->usLastLineOfScrollBackBuf )
                            doneScrollBackMode( hwnd );
                        else
                        {
                            pKShellData->usBaseLineOfScrollBackBuf++;
                            WinSendMsg( WinWindowFromID( WinQueryWindow( hwnd, QW_PARENT ), FID_VERTSCROLL ),
                                        SBM_SETPOS,
                                        MPFROMSHORT( pKShellData->usBaseLineOfScrollBackBuf ),
                                        0);

                            scrollWindow( hwnd, 0, m_lCharHeight, NULL );
                        }
                    }
                    break;

                case SB_PAGEUP :
                    if( pKShellData->usBaseLineOfVioBuf > 0 )
                    {
                        if( pKShellData->ulKShellMode == KSM_NORMAL )
                            initScrollBackMode( hwnd );

                        if( pKShellData->usBaseLineOfScrollBackBuf > 0 )
                        {
                            if( pKShellData->usBaseLineOfScrollBackBuf < m_vmi.row )
                                pKShellData->usBaseLineOfScrollBackBuf = 0;
                            else
                                pKShellData->usBaseLineOfScrollBackBuf -= m_vmi.row;

                            WinSendMsg( WinWindowFromID( WinQueryWindow( hwnd, QW_PARENT ), FID_VERTSCROLL ),
                                        SBM_SETPOS,
                                        MPFROMSHORT( pKShellData->usBaseLineOfScrollBackBuf ),
                                        0);

                            updateWindow( hwnd, NULL );
                        }
                    }
                    break;

                case SB_PAGEDOWN :
                    if( pKShellData->ulKShellMode == KSM_SCROLLBACK )
                    {
                        if( pKShellData->usBaseLineOfScrollBackBuf + m_vmi.row >= pKShellData->usLastLineOfScrollBackBuf )
                            doneScrollBackMode( hwnd );
                        else
                        {
                            pKShellData->usBaseLineOfScrollBackBuf  += m_vmi.row;
                            WinSendMsg( WinWindowFromID( WinQueryWindow( hwnd, QW_PARENT ), FID_VERTSCROLL ),
                                        SBM_SETPOS,
                                        MPFROMSHORT( pKShellData->usBaseLineOfScrollBackBuf ),
                                        0);
                            updateWindow( hwnd, NULL );
                        }
                    }
                    break;

                //case SB_SLIDERPOSITION :
                case SB_SLIDERTRACK :
                {
                    if( pKShellData->ulKShellMode == KSM_NORMAL )
                        initScrollBackMode( hwnd );

                    if( sSlider == pKShellData->usLastLineOfScrollBackBuf )
                        doneScrollBackMode( hwnd );
                    else
                    {
                        SHORT   sDelta = sSlider - pKShellData->usBaseLineOfScrollBackBuf;

                        if( sDelta != 0 )
                        {
                            pKShellData->usBaseLineOfScrollBackBuf += sDelta;

                            scrollWindow( hwnd, 0, sDelta * m_lCharHeight, NULL );
                        }
                    }
                    break;
                }
            }

            return 0;
        }

        case WM_BUTTON1DOWN :
        case WM_BUTTON2DOWN :
        {
            if(( WinGetKeyState( HWND_DESKTOP, VK_BUTTON1 ) & 0x8000 ) &&
               ( WinGetKeyState( HWND_DESKTOP, VK_BUTTON2 ) & 0x8000 ))
            {
                copyFromClipbrd( hwnd );

                return MRFROMLONG( TRUE );
            }
            break;
        }

        case WM_CONTEXTMENU :
        {
            POINTS  pts;
            ULONG   fs = PU_NONE | PU_KEYBOARD | PU_MOUSEBUTTON1 |
                         PU_HCONSTRAIN | PU_VCONSTRAIN;

            WinEnableMenuItem( pKShellData->hwndPopup, IDM_COPY,
                               pKShellData->ulKShellMode == KSM_MARKING );

            WinEnableMenuItem( pKShellData->hwndPopup, IDM_FT2LIB, m_lFt2LibLoadState != STATE_FAILED );
            WinCheckMenuItem( pKShellData->hwndPopup, IDM_FT2LIB, m_fUseFt2Lib );

            pts.x = SHORT1FROMMP( mp1 );
            pts.y = SHORT2FROMMP( mp1 );

            WinPopupMenu( hwnd, hwnd, pKShellData->hwndPopup, pts.x, pts.y, 0, fs );

            return MRFROMLONG( TRUE );
        }

        case WM_BUTTON1MOTIONSTART :
        {
            HPS hps;

            if( pKShellData->ulKShellMode == KSM_MARKING )
            {
                RECTL rcl;

                rcl.xLeft = min( pKShellData->ptsStart.x, pKShellData->ptsEnd.x );
                rcl.yBottom = max( pKShellData->ptsStart.y, pKShellData->ptsEnd.y );
                rcl.xRight = max( pKShellData->ptsStart.x, pKShellData->ptsEnd.x );
                rcl.yTop = min( pKShellData->ptsStart.y, pKShellData->ptsEnd.y );
                convertVio2Win( &rcl );

                pKShellData->fUpdateInvertRect = FALSE;
                updateWindow( hwnd, &rcl );
                pKShellData->fUpdateInvertRect = TRUE;
            }
            else
                initMarkingMode( hwnd );

            pKShellData->ptsEnd.x = pKShellData->ptsStart.x = X_Win2Vio( SHORT1FROMMP( mp1 ));
            pKShellData->ptsEnd.y = pKShellData->ptsStart.y = Y_Win2Vio( SHORT2FROMMP( mp1 ));

            pKShellData->fMarking = TRUE;

            hps = ksGetPS( hwnd );
            invertRect( hps, &pKShellData->ptsStart, &pKShellData->ptsEnd, NULL );
            ksReleasePS( hps );

            WinSetCapture( HWND_DESKTOP, hwnd );

            return MRFROMLONG( TRUE );
        }

        case WM_BUTTON1MOTIONEND :
        {
            WinSetCapture( HWND_DESKTOP, NULLHANDLE );

            pKShellData->fMarking = FALSE;

            return MRFROMLONG( TRUE );
        }

        case WM_MOUSEMOVE :
            if( pKShellData->fMarking )
            {
                HPS    hps;
                POINTS ptsEndNew;
                RECTL  rcl;

                ptsEndNew.x = SHORT1FROMMP( mp1 );
                ptsEndNew.y = SHORT2FROMMP( mp1 );

                WinQueryWindowRect( hwnd, &rcl );

                if( ptsEndNew.x < 0 )
                    ptsEndNew.x = 0;

                if( ptsEndNew.x >= X_Vio2Win( m_vmi.col ))
                    ptsEndNew.x = X_Vio2Win( m_vmi.col ) - 1;

                if( ptsEndNew.y < 0 )
                    ptsEndNew.y = 0;

                if( ptsEndNew.y >= m_vmi.row * m_lCharHeight )
                    ptsEndNew.y = m_vmi.row * m_lCharHeight - 1;

                ptsEndNew.x = X_Win2Vio( ptsEndNew.x );
                ptsEndNew.y = Y_Win2Vio( ptsEndNew.y );

                hps = ksGetPS( hwnd );
                invertRect( hps, &pKShellData->ptsStart, &pKShellData->ptsEnd, &ptsEndNew );
                ksReleasePS( hps );

                pKShellData->ptsEnd.x = ptsEndNew.x;
                pKShellData->ptsEnd.y = ptsEndNew.y;
            }
            break;

        case WM_SIZE :
        {
            LONG rows = SHORT2FROMMP( mp2 ) / m_lCharHeight;
            LONG cols = SHORT1FROMMP( mp2 ) / m_fat.lAveCharWidth;

            SWP swp;

            if( pKShellData->ulKShellMode == KSM_MARKING )
                doneMarkingMode( hwnd );

            WinQueryWindowPos( WinQueryWindow( hwnd, QW_PARENT ), &swp );
            if( swp.fl & SWP_MINIMIZE )
                return 0;

            if( rows < MIN_ROWS )
                rows = MIN_ROWS;

            if( cols < MIN_COLS )
                cols = MIN_COLS;

            if( pKShellData->fInitFrame || ( rows == m_vmi.row && cols == m_vmi.col ))
                return 0;

            if( cols != m_vmi.col )
                calcXInfo( hwnd, cols );

            if( pKShellData->ulKShellMode == KSM_SCROLLBACK )
                resize( hwnd, KSM_SCROLLBACK, rows, cols );

            resize( hwnd, KSM_NORMAL, rows, cols );

            m_vmi.vres = m_vmi.vres / m_vmi.row * rows;
            m_vmi.hres = m_vmi.hres / m_vmi.col * cols;
            m_vmi.row = rows;
            m_vmi.col = cols;

            setTitle( hwnd );
            return 0;
        }

        case KSHELLM_SETCWD :
        {
            PSZ pszCwd = PVOIDFROMMP( mp1 );

            if( strcmp( pKShellData->szCwd, pszCwd ))
            {
                strncpy( pKShellData->szCwd, pszCwd, sizeof( pKShellData->szCwd ) - 1 );
                pKShellData->szCwd[ sizeof( pKShellData->szCwd ) - 1 ] = '\0';

                setTitle( hwnd );
            }

            free( pszCwd );
            return 0;
        }

        case KSHELLM_INITFRAME :
            initFrame( WinQueryWindow( hwnd, QW_PARENT ));
            updateWindow( hwnd, NULL );
            return 0;

        case KSHELLM_SETMODE :
        {
            USHORT usRows = SHORT1FROMMP( mp1 );
            USHORT usCols = SHORT1FROMMP( mp2);
            HWND   hwndFrame = WinQueryWindow( hwnd, QW_PARENT );
            RECTL  rcl;

            if( usRows < MIN_ROWS )
                usRows = MIN_ROWS;

            if( usCols < MIN_COLS )
                usCols = MIN_COLS;

            calcXInfo( hwnd, usCols );

            WinQueryWindowRect( hwnd, &rcl );
            WinMapWindowPoints( hwnd, HWND_DESKTOP, ( PPOINTL )&rcl, 2 );
            rcl.xRight = rcl.xLeft + X_Vio2Win( usCols);
            rcl.yBottom = rcl.yTop - usRows * m_lCharHeight;
            WinCalcFrameRect( hwndFrame, &rcl, FALSE );

            WinSetWindowPos( hwndFrame, NULLHANDLE,
                             rcl.xLeft, rcl.yBottom,  rcl.xRight - rcl.xLeft, rcl.yTop - rcl.yBottom,
                             SWP_MOVE | SWP_SIZE );
            return 0;
        }

        case KSHELLM_UPDATEWINDOW :
        {
            updateWindow( hwnd, ( PRECTL )PVOIDFROMMP( mp1 ));
            return 0;
        }

        case KSHELLM_SCROLLWINDOW :
        {
            PSCROLLWINDOWPARAM pswp = PVOIDFROMMP( mp1 );

            scrollWindow( hwnd, pswp->lDx, pswp->lDy, pswp->fRect ? &pswp->rcl : NULL );
            return 0;
        }

        case KSHELLM_SETCURSOR :
            setCursor( hwnd, ( BOOL )LONGFROMMP( mp1 ));
            return 0;

        case KSHELLM_SETPROCINFO :
        {
            USHORT usDepth = SHORT1FROMMP( mp1 );
            USHORT hMte = SHORT1FROMMP( mp2 );
            CHAR szProcName[ CCHMAXPATH ];

            if( DosQueryModuleName( hMte, sizeof( szProcName ), szProcName ))
                strcpy( szProcName, "\\KShell");
            snprintf( pKShellData->szProcInfo, sizeof( pKShellData->szProcInfo ), "[%d] %s", usDepth, strrchr( szProcName, '\\') + 1 );

            setTitle( hwnd );
            return 0;
        }
    }

    return WinDefWindowProc( hwnd, msg, mp1, mp2 );
}

BOOL init( VOID )
{
    PPIB    ppib;
    CHAR    szSem[ SEM_KSHELL_VIODMN_LEN ];
    CHAR    szMem[ MEM_KSHELL_VIOBUF_LEN ];
    LONG    lResult;
    HPS     hps;
    HDC     hdc;

    DosGetInfoBlocks( NULL, &ppib );

    _ultoa( ppib->pib_ulpid, m_szPid, 16 );

    DosQueryModuleName( ppib->pib_hmte, sizeof( m_szKShellExe ), m_szKShellExe );

    if( !getcwd( m_szStartDir, sizeof( m_szStartDir )))
        m_szStartDir[ 0 ] = '\0';

    strcpy( m_szVioDmnExe, m_szKShellExe );
    strcpy( strrchr( m_szVioDmnExe, '\\') + 1, "viodmn.exe");
    if( access( m_szVioDmnExe, 0 ))
        strcpy( m_szVioDmnExe, "viodmn.exe");

    strcpy( szMem, MEM_KSHELL_VIOBUF_BASE );
    strcat( szMem, m_szPid );

    DosAllocSharedMem(( PPVOID )&m_pVioBuf, szMem, KSHELL_BUFSIZE, fALLOC );

    strcpy( m_szPipeName, PIPE_VIODMN_BASE );
    strcat( m_szPipeName, m_szPid );

    strcpy( szSem, SEM_KSHELL_VIODMN_BASE );
    strcat( szSem, m_szPid );

    DosCreateEventSem( szSem, &m_hevVioDmn, DC_SEM_SHARED, 0 );

    srand( time( NULL ));

    PrfQueryProfileString( HINI_USERPROFILE, PRF_APP, PRF_KEY_FONT, DEFAULT_FONT_FACE, m_fat.szFacename, FACESIZE );

    m_fat.usRecordLength = sizeof( FATTRS );
    m_fat.fsSelection = 0;
    m_fat.lMatch = 0L;
    m_fat.idRegistry = 0;
    m_fat.usCodePage = PrfQueryProfileInt( HINI_USERPROFILE, PRF_APP, PRF_KEY_CP, DEFAULT_CODEPAGE );

    lResult = PrfQueryProfileInt( HINI_USERPROFILE, PRF_APP, PRF_KEY_HEIGHT, DEFAULT_CHAR_HEIGHT );
    m_fat.lMaxBaselineExt = lResult ? lResult : DEFAULT_CHAR_HEIGHT;

    lResult = PrfQueryProfileInt( HINI_USERPROFILE, PRF_APP, PRF_KEY_WIDTH, DEFAULT_CHAR_WIDTH );
    m_fat.lAveCharWidth = lResult ? lResult : DEFAULT_CHAR_WIDTH;

    m_fat.fsType = FATTR_TYPE_MBCS | FATTR_TYPE_DBCS;
    m_fat.fsFontUse = FATTR_FONTUSE_NOMIX;

    lResult = PrfQueryProfileInt( HINI_USERPROFILE, PRF_APP, PRF_KEY_SIZE, DEFAULT_CHAR_PTS );
    m_fxPointSize = MAKEFIXED( lResult ? lResult : DEFAULT_CHAR_PTS, 0 );

    initDBCSEnv( m_fat.usCodePage );

    lResult = PrfQueryProfileInt( HINI_USERPROFILE, PRF_APP, PRF_KEY_FT2LIB, FALSE );
    m_fUseFt2Lib = lResult ? lResult : FALSE;

    setFontMode();

    hps = ksGetScreenPS( HWND_DESKTOP );
    hdc = GpiQueryDevice( hps );
    DevQueryCaps( hdc, CAPS_HORIZONTAL_FONT_RES, 1, &m_lHoriFontRes );
    DevQueryCaps( hdc, CAPS_VERTICAL_FONT_RES, 1, &m_lVertFontRes );
    ksReleasePS( hps );

    return TRUE;
}

VOID done( VOID )
{
    free( m_aptlPos );
    free( m_alXInc );

    if( m_lFt2LibLoadState == STATE_LOADED )
        freeFt2Lib();

    DosCloseEventSem( m_hevVioDmn );

    DosFreeMem( m_pVioBuf );
}

VOID initDBCSEnv( USHORT usCP )
{
    COUNTRYCODE cc;
    UCHAR       uchDBCSInfo[ 12 ];
    int         i, j;

    m_fDBCSEnv = FALSE;
    memset( m_afDBCSLeadByte, 0, sizeof( m_afDBCSLeadByte ));

    cc.country = 0;
    cc.codepage = usCP ;

    if( DosQueryDBCSEnv( sizeof( uchDBCSInfo ), &cc, uchDBCSInfo ) == 0 )
    {
        for( i = 0; uchDBCSInfo[ i ] != 0 || uchDBCSInfo[ i + 1 ] != 0; i += 2 )
        {
            for( j = uchDBCSInfo[ i ]; j <= uchDBCSInfo[ i + 1 ]; j++ )
            {
                m_afDBCSLeadByte[ j ] = TRUE;
                m_fDBCSEnv = TRUE;
            }
        }
    }
}

VOID calcXInfo( HWND hwnd, LONG lXChars )
{
    PKSHELLDATA pksd = WinQueryWindowPtr( hwnd, 0 );

    HPS         hps;
    SIZEF       sizef;
    FONTMETRICS fm;
    int         i;

    m_aptlPos = realloc( m_aptlPos, sizeof( *m_aptlPos ) * ( lXChars + 1 ));
    m_alXInc = realloc( m_alXInc, sizeof( *m_alXInc ) * lXChars );

    hps = ksGetPS( hwnd );

    ksCreateLogFont( hps, NULL, 1L, &m_fat );
    ksSetCharSet( hps, 1L );

    sizef.cx = (( m_fxPointSize * m_lHoriFontRes / 72 ) + 0x10000L ) & -0x20000L; // nearest even size
    sizef.cy = m_fxPointSize * m_lVertFontRes / 72;

    ksSetCharBox( hps, &sizef );

    ksQueryFontMetrics( hps, sizeof( FONTMETRICS ), &fm );

    // check Ft2Lib bug
    // Ft2Lib expects the indexes of incremental values in characters not in bytes. This affects to DBCS only.
    pksd->fFt2LibBug = FALSE;
    if( fm.fsType & ( FM_TYPE_MBCS | FM_TYPE_DBCS ))
    {
        #define FT2LIB_BUGSTR       "\xE0\xB0"
        #define FT2LIB_BUGSTR_LEN   ( sizeof( FT2LIB_BUGSTR ) - 1 )

        POINTL ptl0 = { 0, 0 };
        POINTL aptl[ FT2LIB_BUGSTR_LEN + 1 ];
        LONG   alXInc[ FT2LIB_BUGSTR_LEN ];

        alXInc[ 0 ] = m_fat.lAveCharWidth * 2;
        alXInc[ 1 ] = 0;
        ksQueryCharStringPosAt( hps, &ptl0, CHS_VECTOR, FT2LIB_BUGSTR_LEN, FT2LIB_BUGSTR, alXInc, &aptl );
        pksd->fFt2LibBug = aptl[ FT2LIB_BUGSTR_LEN ].x - aptl[ 0 ].x != alXInc[ 0 ];

        #undef FT2LIB_BUGSTR
        #undef FT2LIB_BUGSTR_LEN
    }
    dprintf("FT2LIB bug %s for [%s] font\n", pksd->fFt2LibBug ? "DETECTED" : "NOT detected", m_fat.szFacename );

    for( i = 0; i < lXChars + 1; i++ )
        m_aptlPos[ i ].x = i * m_fat.lAveCharWidth;

    for( i = 0; i < lXChars; i++ )
        m_alXInc[ i ] = m_aptlPos[ i + 1 ].x - m_aptlPos[ i ].x;

    m_lCharHeight = fm.lMaxBaselineExt + fm.lExternalLeading;
    m_lMaxDescender = fm.lMaxDescender;

    ksReleasePS( hps );
}

static VOID randomizeRect( PRECTL prcl )
{
    LONG    cxScreen = WinQuerySysValue( HWND_DESKTOP, SV_CXSCREEN );
    LONG    cyScreen = WinQuerySysValue( HWND_DESKTOP, SV_CYSCREEN );

    LONG    newX, newY;

    newX = ( rand() % ( cxScreen - ( prcl->xRight - prcl->xLeft )));
    newY = ( rand() % ( cyScreen - ( prcl->yTop - prcl->yBottom )));

    prcl->xRight = newX + ( prcl->xRight - prcl->xLeft );
    prcl->yTop = newY + ( prcl->yTop - prcl->yBottom );

    prcl->xLeft = newX;
    prcl->yBottom = newY;

}

VOID initFrame( HWND hwndFrame )
{
    static BOOL fInitFirst = TRUE;

    HWND        hwndSysMenu;
    HWND        hwndClient;
    PKSHELLDATA pksd;
    MENUITEM    mi;
    RECTL       rcl;
    SWP         swp;

    if( fInitFirst )
    {
        hwndSysMenu = WinWindowFromID( hwndFrame, FID_SYSMENU );
        WinSendMsg( hwndSysMenu, MM_QUERYITEM, MPFROM2SHORT( SC_SYSMENU, FALSE ), ( MPARAM )&mi );

        hwndSysMenu = mi.hwndSubMenu;
        WinSendMsg( hwndSysMenu, MM_QUERYITEM, MPFROM2SHORT( SC_CLOSE, FALSE ), ( MPARAM )&mi );

        mi.iPosition += 2;
        mi.afStyle = MIS_TEXT;
        mi.afAttribute = 0;
        mi.id = IDM_CODEPAGE;
        mi.hwndSubMenu = NULLHANDLE;
        mi.hItem = 0;
        WinSendMsg( hwndSysMenu, MM_INSERTITEM, ( MPARAM )&mi, ( MPARAM )"Codepage..." );

        mi.iPosition++;
        mi.afStyle = MIS_TEXT;
        mi.afAttribute = 0;
        mi.id = IDM_FONT;
        mi.hwndSubMenu = NULLHANDLE;
        mi.hItem = 0;
        WinSendMsg( hwndSysMenu, MM_INSERTITEM, ( MPARAM )&mi, ( MPARAM )"Font..." );

        mi.iPosition++;
        mi.afStyle = MIS_SEPARATOR;
        mi.afAttribute = 0;
        mi.id = 0;
        mi.hwndSubMenu = NULLHANDLE;
        mi.hItem = 0;
        WinSendMsg( hwndSysMenu, MM_INSERTITEM, ( MPARAM )&mi, 0 );

        WinEnableWindow( WinWindowFromID( hwndFrame, FID_VERTSCROLL ), FALSE );
    }

    setFontMode();

    hwndClient = WinWindowFromID( hwndFrame, FID_CLIENT );

    calcXInfo( hwndClient, m_vmi.col );

    WinQueryWindowRect( hwndClient, &rcl );
    WinMapWindowPoints( hwndClient, HWND_DESKTOP, ( PPOINTL )&rcl, 2 );
    rcl.xRight = rcl.xLeft + X_Vio2Win( m_vmi.col );
    rcl.yTop = rcl.yBottom + m_lCharHeight * m_vmi.row;
    WinCalcFrameRect( hwndFrame, &rcl, FALSE );

    if( fInitFirst )
    {
        randomizeRect( &rcl );
        fInitFirst = FALSE;
    }
    else
    {
        RECTL rclFrame;

        WinQueryWindowRect( hwndFrame, &rclFrame );
        WinMapWindowPoints( hwndFrame, HWND_DESKTOP, ( PPOINTL)&rclFrame, 2 );

        WinOffsetRect( WinQueryAnchorBlock( hwndFrame ), &rcl, 0, rclFrame.yTop - rcl.yTop );
    }

    pksd = WinQueryWindowPtr( hwndClient, 0 );

    WinQueryWindowPos( hwndFrame, &swp );

    if( swp.fl & SWP_MAXIMIZE )
    {
        pksd->fInitFrame = FALSE;

        rcl.xLeft = swp.x;
        rcl.yBottom = swp.y;
        rcl.xRight = rcl.xLeft + swp.cx;
        rcl.yTop = rcl.yBottom + swp.cy;
        WinCalcFrameRect( hwndFrame, &rcl, TRUE );

        WinSendMsg( hwndClient, WM_SIZE, MPFROM2SHORT( 0, 0 ), MPFROM2SHORT( rcl.xRight - rcl.xLeft, rcl.yTop - rcl.yBottom ));
    }
    else
    {
        pksd->fInitFrame = TRUE;

        WinSetWindowPos( hwndFrame, HWND_TOP,
                         rcl.xLeft, rcl.yBottom,
                         rcl.xRight - rcl.xLeft,
                         rcl.yTop - rcl.yBottom,
                         SWP_SIZE | SWP_MOVE | SWP_ZORDER | SWP_SHOW | SWP_ACTIVATE );

        pksd->fInitFrame = FALSE;
    }
}

BOOL    callVioDmn( USHORT usMsg )
{
    static  BOOL fQuit = FALSE;

    USHORT  usAck;
    ULONG   cbActual;

    ULONG   rc;

    if( fQuit )
        return TRUE;

    do
    {
        rc = DosCallNPipe( m_szPipeName,
                           &usMsg, sizeof( usMsg ),
                           &usAck, sizeof( usAck ), &cbActual,
                           10000L );

        if( rc == ERROR_PIPE_BUSY )
            while( DosWaitNPipe( m_szPipeName, -1 ) == ERROR_INTERRUPT );
        else if( rc )
            DosSleep( 1 );

    } while( rc );

    if( usAck == MSG_QUIT )
        fQuit = TRUE;

    return fQuit;
}

// Leave the current directories of all drives at their roots, and change
// the current drive to the boot drive, not to occupy any directory. Call
// this after starting a child which should inherit the current directory
static VOID releaseCurDirs( VOID )
{
    ULONG ulDisk;
    ULONG ulMap;
    ULONG cb;
    CHAR  szDir[ CCHMAXPATH ];
    CHAR  szRoot[] = "?:\\";

    // do not pop up hard errors for removable drives without media
    DosError( FERR_DISABLEHARDERR );

    DosQueryCurrentDisk( &ulDisk, &ulMap );
    for( ulDisk = 1; ulDisk <= 26; ulDisk++ )
    {
        cb = sizeof( szDir );
        if(( ulMap & ( 1UL << ( ulDisk - 1 ))) &&
           DosQueryCurrentDir( ulDisk, szDir, &cb ) == 0 && szDir[ 0 ])
        {
            szRoot[ 0 ] = 'A' + ulDisk - 1;
            DosSetCurrentDir( szRoot );
        }
    }

    DosQuerySysInfo( QSV_BOOT_DRIVE, QSV_BOOT_DRIVE, &ulDisk, sizeof( ulDisk ));
    DosSetDefaultDisk( ulDisk );

    DosError( FERR_ENABLEHARDERR );
}

// Make an environment for viodmn with the CWD code at the beginning of PROMPT
static PCHAR makeVioDmnEnv( VOID )
{
    PPIB    ppib;
    PCHAR   pszEnv;
    PCHAR   pszNewEnv;
    PCHAR   pszDest;
    PCHAR   psz;
    ULONG   cb;
    BOOL    fPrompt = FALSE;

    DosGetInfoBlocks( NULL, &ppib );

    pszEnv = ppib->pib_pchenv;

    // size of the environment including the last null
    for( psz = pszEnv; *psz; psz += strlen( psz ) + 1 )
        /* nothing */;
    cb = psz - pszEnv + 1;

    pszNewEnv = malloc( cb + sizeof("PROMPT=") + sizeof( PROMPT_CWD_CODE ) +
                        sizeof( PROMPT_DEFAULT ));
    if( !pszNewEnv )
        return NULL;

    pszDest = pszNewEnv;
    for( psz = pszEnv; *psz; psz += strlen( psz ) + 1 )
    {
        if( !strnicmp( psz, "PROMPT=", 7 ))
        {
            fPrompt = TRUE;

            // do not insert if already inserted, i.e. KShell in KShell
            if( strnicmp( psz + 7, PROMPT_CWD_CODE, strlen( PROMPT_CWD_CODE )))
            {
                pszDest += sprintf( pszDest, "PROMPT=%s%s",
                                    PROMPT_CWD_CODE, psz + 7 ) + 1;
                continue;
            }
        }

        strcpy( pszDest, psz );
        pszDest += strlen( psz ) + 1;
    }

    if( !fPrompt )
        pszDest += sprintf( pszDest, "PROMPT=%s%s",
                            PROMPT_CWD_CODE, PROMPT_DEFAULT ) + 1;

    *pszDest = '\0';

    return pszNewEnv;
}

BOOL startVioDmn( VOID )
{
    STARTDATA   stdata;
    CHAR        szInput[ 256 ];
    CHAR        ObjectBuffer[ 256 ];
    PCHAR       pszEnv;
    BOOL        fResult;

    strcpy( szInput, m_szPid );
    strcat( szInput, " " );
    strcat( szInput, VIODMN_MAGIC );

    pszEnv = makeVioDmnEnv();

    stdata.Length = sizeof( stdata );
    stdata.Related = SSF_RELATED_INDEPENDENT;
    stdata.FgBg = SSF_FGBG_BACK;
    stdata.TraceOpt = SSF_TRACEOPT_NONE;
    stdata.PgmTitle = "VIO Daemon";
    stdata.PgmName = m_szVioDmnExe;
    stdata.PgmInputs = szInput;
    stdata.TermQ = 0;
    stdata.Environment = ( PBYTE )pszEnv;
    stdata.InheritOpt = SSF_INHERTOPT_PARENT;
    stdata.SessionType = SSF_TYPE_FULLSCREEN;
    stdata.IconFile = 0;
    stdata.PgmHandle = 0;
    stdata.PgmControl = SSF_CONTROL_INVISIBLE;
    stdata.ObjectBuffer = ObjectBuffer;
    stdata.ObjectBuffLen = sizeof( ObjectBuffer );

    fResult = DosStartSession( &stdata, &m_sidVioDmn, &m_pidVioDmn ) == 0;

    free( pszEnv );

    return fResult;
}

VOID waitVioDmn( VOID )
{
    while( DosWaitEventSem( m_hevVioDmn, SEM_INDEFINITE_WAIT ) == ERROR_INTERRUPT );
}

#define isFullRect( tr, lc, br, rc ) ((( tr ) == 0 ) && (( lc ) == 0 ) && \
                                      (( br ) == m_vmi.row - 1 ) && (( rc ) == m_vmi.col -1 ))

// The functions below are called by the pipe thread. Let the PM thread draw
// the window. ft2lib holds its global mutex while it waits for a PM lock, so
// drawing from both of the threads deadlocks on SMP. WinSendMsg() waits for
// the drawing, so the buffer is not changed until it is drawn.

static VOID sendUpdateWindow( HWND hwnd, PRECTL prcl )
{
    WinSendMsg( hwnd, KSHELLM_UPDATEWINDOW, MPFROMP( prcl ), 0 );
}

static VOID sendScrollWindow( HWND hwnd, LONG lDx, LONG lDy, PRECTL prcl )
{
    SCROLLWINDOWPARAM swp;

    swp.lDx = lDx;
    swp.lDy = lDy;
    swp.fRect = prcl != NULL;
    if( prcl )
        swp.rcl = *prcl;

    WinSendMsg( hwnd, KSHELLM_SCROLLWINDOW, MPFROMP( &swp ), 0 );
}

static VOID sendSetCursor( HWND hwnd, BOOL fCreate )
{
    WinSendMsg( hwnd, KSHELLM_SETCURSOR, MPFROMLONG( fCreate ), 0 );
}

static VOID vioGetBuf( HWND hwnd, PPVOID LVBPtr, PUSHORT pusLen )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    if( pKShellData->pLVB == NULL || pKShellData->usLVBLen != m_vmi.row * m_vmi.col * VIO_CELLSIZE )
    {
        DosFreeMem( pKShellData->pLVB );
        pKShellData->pLVB = NULL;

        pKShellData->usLVBLen = m_vmi.row * m_vmi.col * VIO_CELLSIZE;
        DosAllocSharedMem( &pKShellData->pLVB, NULL, pKShellData->usLVBLen, fALLOCSHR );
    }

    *LVBPtr = pKShellData->pLVB;
    *pusLen = pKShellData->usLVBLen;
}

static VOID vioGetCurPos( HWND hwnd, PUSHORT pusRow, PUSHORT pusCol )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    *pusRow = pKShellData->y;
    *pusCol = pKShellData->x;
}

static VOID vioGetCurType( HWND hwnd, PVIOCURSORINFO pvci )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    memcpy( pvci, &pKShellData->ci, sizeof( VIOCURSORINFO ));
}

static VOID vioGetMode( HWND hwnd, PVIOMODEINFO pvmi )
{
    memcpy( pvmi, &m_vmi, sizeof( VIOMODEINFO ));
}

static VOID vioShowBuf( HWND hwnd, USHORT usOfs, USHORT usLen )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    USHORT usRow;
    USHORT usCol;
    INT    y;
    RECTL  rcl;

    if( pKShellData->ulKShellMode == KSM_NORMAL )
    {
        usOfs /= VIO_CELLSIZE;
        usLen /= VIO_CELLSIZE;
        usRow = usOfs / m_vmi.col;
        usCol = usOfs % m_vmi.col;

        memcpy(( PUSHORT )getPtrOfVioBuf( pKShellData ) + usOfs, ( PUSHORT )pKShellData->pLVB + usOfs, usLen * VIO_CELLSIZE );

        for( y = usRow; ( y < m_vmi.row ) && ( usLen > 0 ); y++ )
        {
            rcl.xLeft = usCol;
            rcl.yBottom = rcl.yTop = y;
            rcl.xRight = min( usCol + usLen, m_vmi.col ) - 1;
            usLen -= rcl.xRight - rcl.xLeft + 1;
            convertVio2Win( &rcl );
            sendUpdateWindow( hwnd, &rcl );

            usCol = 0;
        }
    }
}

static VOID vioSetCurPos( HWND hwnd, USHORT usRow, USHORT usCol )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    pKShellData->x = usCol;
    pKShellData->y = usRow;

    if( pKShellData->ulKShellMode == KSM_NORMAL )
        sendSetCursor( hwnd, TRUE );
}

static VOID vioSetCurType( HWND hwnd, PVIOCURSORINFO pvci )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    USHORT usCellHeight = m_vmi.vres / m_vmi.row;

    if(( SHORT )pvci->yStart < 0 )
        pvci->yStart = ( usCellHeight * ( -( SHORT )pvci->yStart ) + 99 ) / 100 - 1;

    if(( SHORT )pvci->cEnd < 0 )
        pvci->cEnd = ( usCellHeight * ( -( SHORT )pvci->cEnd ) + 99 ) / 100 - 1;

    if( pvci->yStart >= usCellHeight )
        pvci->yStart = usCellHeight - 1;

    if( pvci->cEnd > 31 )
        pvci->cEnd = 31;

    memcpy( &pKShellData->ci, pvci, sizeof( VIOCURSORINFO ));

    if( pKShellData->ulKShellMode == KSM_NORMAL )
        sendSetCursor( hwnd, TRUE );
}

static VOID vioSetMode( HWND hwnd, PVIOMODEINFO pvmi )
{
    if( m_vmi.row == pvmi->row && m_vmi.col == pvmi->col )
        return;

    WinPostMsg( hwnd, KSHELLM_SETMODE, MPFROMSHORT( pvmi->row ), MPFROMSHORT( pvmi->col ));
}

static VOID vioReadCharStr( HWND hwnd, PCH pchChar, PUSHORT pusLen, USHORT usRow, USHORT usCol )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    PUSHORT pBuf;
    USHORT  usLen;
    INT     x, y;

    usLen = *pusLen;
    pBuf = ( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( usRow * m_vmi.col ) + usCol;
    for( y = usRow; ( y < m_vmi.row ) && ( usLen > 0 ); y++ )
    {
        for( x = usCol; ( x < m_vmi.col ) && ( usLen > 0 ); x++, usLen-- )
        {
           *pchChar = LOUSHORT( *pBuf++ );
           if( *pchChar == 0 )
               *pchChar = 0x20;

           pchChar++;
        }

        usCol = 0;
    }

    *pusLen -= usLen;
}

static VOID vioReadCellStr( HWND hwnd, PUSHORT pusCell, PUSHORT pusLen, USHORT usRow, USHORT usCol )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    PUSHORT pBuf;
    USHORT  usLen;
    INT     x, y;

    usLen = *pusLen / VIO_CELLSIZE;
    *pusLen = usLen * VIO_CELLSIZE;
    pBuf = ( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( usRow * m_vmi.col ) + usCol;
    for( y = usRow; ( y < m_vmi.row ) && ( usLen > 0 ); y++ )
    {
        for( x = usCol; ( x < m_vmi.col ) && ( usLen > 0 ); x++, usLen-- )
        {
           *pusCell = *pBuf++;
           if( LOUSHORT( *pusCell ) == 0 )
               *pusCell = MAKEUSHORT( 0x20, HIUSHORT( *pusCell ));

           pusCell++;
        }

        usCol = 0;
    }

    *pusLen -= usLen * VIO_CELLSIZE;
}

static VOID vioWrtNChar( HWND hwnd, CHAR ch, USHORT usTimes, USHORT usRow, USHORT usCol )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    PCH     pBuf;
    INT     x, y;
    RECTL   rcl;

    pBuf = ( PCH )(( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( usRow * m_vmi.col ) + usCol );
    for( y = usRow; ( y < m_vmi.row ) && ( usTimes > 0 ); y++ )
    {
        for( x = usCol; ( x < m_vmi.col ) && ( usTimes > 0 ); x++, usTimes--, pBuf += VIO_CELLSIZE )
        {
           *pBuf = ch;
        }

        if( pKShellData->ulKShellMode == KSM_NORMAL )
        {
            rcl.xLeft = usCol;
            rcl.yBottom = rcl.yTop = y;
            rcl.xRight = x - 1;
            convertVio2Win( &rcl );
            sendUpdateWindow( hwnd, &rcl );
        }

        usCol = 0;
    }

}

static VOID vioWrtNAttr( HWND hwnd, BYTE bAttr, USHORT usTimes, USHORT usRow, USHORT usCol )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    PBYTE   pBuf;
    INT     x, y;
    RECTL   rcl;

    pBuf = ( PBYTE )(( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( usRow * m_vmi.col ) + usCol ) + 1;
    for( y = usRow; ( y < m_vmi.row ) && ( usTimes > 0 ); y++ )
    {
        for( x = usCol; ( x < m_vmi.col ) && ( usTimes > 0 ); x++, usTimes--, pBuf += VIO_CELLSIZE )
        {
           *pBuf = bAttr;
        }

        if( pKShellData->ulKShellMode == KSM_NORMAL )
        {
            rcl.xLeft = usCol;
            rcl.yBottom = rcl.yTop = y;
            rcl.xRight = x - 1;
            convertVio2Win( &rcl );
            sendUpdateWindow( hwnd, &rcl );
        }

        usCol = 0;
    }

}

static VOID vioWrtNCell( HWND hwnd, USHORT usCell, USHORT usTimes, USHORT usRow, USHORT usCol )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    PUSHORT pBuf;
    INT     x, y;
    RECTL   rcl;

    pBuf = ( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( usRow * m_vmi.col ) + usCol;
    for( y = usRow; ( y < m_vmi.row ) && ( usTimes > 0 ); y++ )
    {
        for( x = usCol; ( x < m_vmi.col ) && ( usTimes > 0 ); x++, usTimes-- )
        {
           *pBuf++ = usCell;
        }

        if( pKShellData->ulKShellMode == KSM_NORMAL )
        {
            rcl.xLeft = usCol;
            rcl.yBottom = rcl.yTop = y;
            rcl.xRight = x - 1;
            convertVio2Win( &rcl );
            sendUpdateWindow( hwnd, &rcl );
        }

        usCol = 0;
    }
}

static VOID vioWrtCharStr( HWND hwnd, PCH pch, USHORT usLen, USHORT usRow, USHORT usCol )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    PUSHORT pBuf;
    INT     x, y;
    RECTL   rcl;

    pBuf = ( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( usRow * m_vmi.col ) + usCol;
    for( y = usRow; ( y < m_vmi.row ) && ( usLen > 0 ); y++ )
    {
        for( x = usCol; ( x < m_vmi.col ) && ( usLen > 0 ); x++, usLen--, pBuf++ )
        {
           *pBuf = MAKEUSHORT( *pch++, HIUCHAR( *pBuf ));
        }

        if( pKShellData->ulKShellMode == KSM_NORMAL )
        {
            rcl.xLeft = usCol;
            rcl.yBottom = rcl.yTop = y;
            rcl.xRight = x - 1;
            convertVio2Win( &rcl );
            sendUpdateWindow( hwnd, &rcl );
        }

        usCol = 0;
    }
}

static VOID vioWrtCharStrAtt( HWND hwnd, PCH pch, USHORT usLen, USHORT usRow, USHORT usCol, BYTE bAttr )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    PUSHORT pBuf;
    INT     x, y;
    RECTL   rcl;

    pBuf = ( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( usRow * m_vmi.col ) + usCol;
    for( y = usRow; ( y < m_vmi.row ) && ( usLen > 0 ); y++ )
    {
        for( x = usCol; ( x < m_vmi.col ) && ( usLen > 0 ); x++, usLen-- )
        {
           *pBuf++ = MAKEUSHORT( *pch++, bAttr );
        }

        if( pKShellData->ulKShellMode == KSM_NORMAL )
        {
            rcl.xLeft = usCol;
            rcl.yBottom = rcl.yTop = y;
            rcl.xRight = x - 1;
            convertVio2Win( &rcl );
            sendUpdateWindow( hwnd, &rcl );
        }

        usCol = 0;
    }
}

static VOID vioWrtCellStr( HWND hwnd, PUSHORT pusCell, USHORT usLen, USHORT usRow, USHORT usCol )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    PUSHORT pBuf;
    INT     x, y;
    RECTL   rcl;

    usLen /= VIO_CELLSIZE;
    pBuf = ( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( usRow * m_vmi.col ) + usCol;
    for( y = usRow; ( y < m_vmi.row ) && ( usLen > 0 ); y++ )
    {
        for( x = usCol; ( x < m_vmi.col ) && ( usLen > 0 ); x++, usLen-- )
        {
           *pBuf++ = *pusCell++;
        }

        if( pKShellData->ulKShellMode == KSM_NORMAL )
        {
            rcl.xLeft = usCol;
            rcl.yBottom = rcl.yTop = y;
            rcl.xRight = x - 1;
            convertVio2Win( &rcl );
            sendUpdateWindow( hwnd, &rcl );
        }

        usCol = 0;
    }
}

static VOID vioScrollUp( HWND hwnd, USHORT usTopRow, USHORT usLeftCol, USHORT usBottomRow, USHORT usRightCol, USHORT usLines, USHORT usCell )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    PUSHORT pBuf;
    INT     x, y;

    if( usLeftCol >= m_vmi.col )
        usLeftCol = m_vmi.col - 1;

    if( usRightCol >= m_vmi.col )
        usRightCol = m_vmi.col - 1;

    if( usBottomRow >= m_vmi.row )
        usBottomRow = m_vmi.row - 1;

    if( usTopRow >= m_vmi.row )
        usTopRow = m_vmi.row - 1;

    if( usLines >= ( usBottomRow - usTopRow + 1 ))
        usLines = usBottomRow - usTopRow + 1;

    if( isFullRect( usTopRow, usLeftCol, usBottomRow, usRightCol ))
    {
        if( pKShellData->usBaseLineOfVioBuf + usLines > KSHELL_SCROLLBACK_LINES ) // Scroll buf full ?
        {
            pBuf = ( PUSHORT )pKShellData->pVioBuf + usLines * m_vmi.col;
            memmove( pKShellData->pVioBuf, pBuf, ( KSHELL_SCROLLBACK_LINES + m_vmi.row - usLines ) * m_vmi.col * VIO_CELLSIZE );
            moveBaseLineOfVioBufTo( hwnd, KSHELL_SCROLLBACK_LINES );
        }
        else
            moveBaseLineOfVioBuf( hwnd, usLines );
    }
    else
    {
        for( y = usTopRow; y <= usBottomRow - usLines; y++ )
        {
            pBuf = ( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( y * m_vmi.col ) + usLeftCol;
            memmove( pBuf, pBuf + ( usLines * m_vmi.col ), ( usRightCol - usLeftCol + 1 ) * VIO_CELLSIZE );
        }
    }

    for( y = usBottomRow - usLines + 1; y <= usBottomRow; y++ )
    {
        pBuf = ( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( y * m_vmi.col ) + usLeftCol;
        for( x = usLeftCol; x <= usRightCol; x++ )
            *pBuf++ = usCell;
    }

    if( pKShellData->ulKShellMode == KSM_NORMAL )
    {
        RECTL   rcl;

        rcl.xLeft = usLeftCol;
        rcl.yBottom = usBottomRow;
        rcl.xRight = usRightCol;
        rcl.yTop = usTopRow;
        convertVio2Win( &rcl );

        sendSetCursor( hwnd, FALSE );

        sendScrollWindow( hwnd, 0, usLines * m_lCharHeight, &rcl );

        sendSetCursor( hwnd, TRUE );
    }

}

static VOID vioScrollDn( HWND hwnd, USHORT usTopRow, USHORT usLeftCol, USHORT usBottomRow, USHORT usRightCol, USHORT usLines, USHORT usCell )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    PUSHORT pBuf;
    BOOL    fFullRect;
    BOOL    fClearScreen = FALSE;
    INT     x, y;

    if( usLeftCol >= m_vmi.col )
        usLeftCol = m_vmi.col - 1;

    if( usRightCol >= m_vmi.col )
        usRightCol = m_vmi.col - 1;

    if( usBottomRow >= m_vmi.row )
        usBottomRow = m_vmi.row - 1;

    if( usTopRow >= m_vmi.row )
        usTopRow = m_vmi.row - 1;

    fFullRect = isFullRect( usTopRow, usLeftCol, usBottomRow, usRightCol );

    if( usLines >= ( usBottomRow - usTopRow + 1 ))
    {
        usLines = usBottomRow - usTopRow + 1;
        fClearScreen = fFullRect;
    }

    if( !fClearScreen )
    {
        for( y = usBottomRow; y >= usTopRow + usLines; y-- )
        {
            pBuf = ( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( y * m_vmi.col ) + usLeftCol;
            memmove( pBuf, pBuf - ( usLines * m_vmi.col ), ( usRightCol - usLeftCol + 1 ) * VIO_CELLSIZE );
        }
    }
    else
    {
        if( pKShellData->usBaseLineOfVioBuf + m_vmi.row > KSHELL_SCROLLBACK_LINES ) // Scroll buf full ?
        {
            pBuf = ( PUSHORT )pKShellData->pVioBuf + m_vmi.row * m_vmi.col;
            memmove( pKShellData->pVioBuf, pBuf, ( KSHELL_SCROLLBACK_LINES + m_vmi.row - m_vmi.row ) * m_vmi.col * VIO_CELLSIZE );

            moveBaseLineOfVioBufTo( hwnd, KSHELL_SCROLLBACK_LINES );
        }
        else
            moveBaseLineOfVioBuf( hwnd, m_vmi.row );
    }

    for( y = usTopRow; y < usTopRow + usLines; y++ )
    {
        pBuf = ( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( y * m_vmi.col ) + usLeftCol;
        for( x = usLeftCol; x <= usRightCol; x++ )
            *pBuf++ = usCell;
    }

    if( pKShellData->ulKShellMode == KSM_NORMAL )
    {
        RECTL   rcl;

        rcl.xLeft = usLeftCol;
        rcl.yBottom = usBottomRow;
        rcl.xRight = usRightCol;
        rcl.yTop = usTopRow;
        convertVio2Win( &rcl );

        sendSetCursor( hwnd, FALSE );

        sendScrollWindow( hwnd, 0, -usLines * m_lCharHeight, &rcl );

        sendSetCursor( hwnd, TRUE );
    }
}

static VOID vioScrollLf( HWND hwnd, USHORT usTopRow, USHORT usLeftCol, USHORT usBottomRow, USHORT usRightCol, USHORT usCols, USHORT usCell )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    PUSHORT pBuf;
    BOOL    fFullRect;
    BOOL    fClearScreen = FALSE;
    INT     x, y;

    if( usLeftCol >= m_vmi.col )
        usLeftCol = m_vmi.col - 1;

    if( usRightCol >= m_vmi.col )
        usRightCol = m_vmi.col - 1;

    if( usBottomRow >= m_vmi.row )
        usBottomRow = m_vmi.row - 1;

    if( usTopRow >= m_vmi.row )
        usTopRow = m_vmi.row - 1;

    fFullRect = isFullRect( usTopRow, usLeftCol, usBottomRow, usRightCol );

    if( usCols >= ( usRightCol - usLeftCol + 1 ))
    {
        usCols = usRightCol - usLeftCol + 1;
        fClearScreen = fFullRect;
    }

    if( !fClearScreen )
    {
        for( y = usTopRow; y <= usBottomRow; y++ )
        {
            pBuf = ( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( y * m_vmi.col ) + usLeftCol;
            memmove( pBuf, pBuf + usCols, ( usRightCol - usLeftCol + 1 - usCols ) * VIO_CELLSIZE );
        }
    }
    else
    {
        if( pKShellData->usBaseLineOfVioBuf + m_vmi.row > KSHELL_SCROLLBACK_LINES ) // Scroll buf full ?
        {
            pBuf = ( PUSHORT )pKShellData->pVioBuf + m_vmi.row * m_vmi.col;
            memmove( pKShellData->pVioBuf, pBuf, ( KSHELL_SCROLLBACK_LINES + m_vmi.row - m_vmi.row ) * m_vmi.col * VIO_CELLSIZE );

            moveBaseLineOfVioBufTo( hwnd, KSHELL_SCROLLBACK_LINES );
        }
        else
            moveBaseLineOfVioBuf( hwnd, m_vmi.row );
    }

    for( y = usTopRow; y <= usBottomRow; y++ )
    {
        pBuf = ( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( y * m_vmi.col ) + usRightCol - usCols + 1;
        for( x = usRightCol - usCols + 1; x <= usRightCol; x++ )
            *pBuf++ = usCell;
    }

    if( pKShellData->ulKShellMode == KSM_NORMAL )
    {
        RECTL   rcl;

        rcl.xLeft = usLeftCol;
        rcl.yBottom = usBottomRow;
        rcl.xRight = usRightCol;
        rcl.yTop = usTopRow;
        convertVio2Win( &rcl );

        sendSetCursor( hwnd, FALSE );

        sendScrollWindow( hwnd, X_Vio2Win( usLeftCol ) - X_Vio2Win( usLeftCol + usCols ), 0, &rcl );

        sendSetCursor( hwnd, TRUE );
    }

}

static VOID vioScrollRt( HWND hwnd, USHORT usTopRow, USHORT usLeftCol, USHORT usBottomRow, USHORT usRightCol, USHORT usCols, USHORT usCell )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    PUSHORT pBuf;
    BOOL    fFullRect;
    BOOL    fClearScreen = FALSE;
    INT     x, y;

    if( usLeftCol >= m_vmi.col )
        usLeftCol = m_vmi.col - 1;

    if( usRightCol >= m_vmi.col )
        usRightCol = m_vmi.col - 1;

    if( usBottomRow >= m_vmi.row )
        usBottomRow = m_vmi.row - 1;

    if( usTopRow >= m_vmi.row )
        usTopRow = m_vmi.row - 1;

    fFullRect = isFullRect( usTopRow, usLeftCol, usBottomRow, usRightCol );

    if( usCols >= ( usRightCol - usLeftCol + 1 ))
    {
        usCols = usRightCol - usLeftCol + 1;
        fClearScreen = fFullRect;
    }

    if( !fClearScreen )
    {
        for( y = usTopRow; y <= usBottomRow; y++ )
        {
            pBuf = ( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( y * m_vmi.col ) + usLeftCol;
            memmove( pBuf + usCols, pBuf, ( usRightCol - usLeftCol + 1 - usCols ) * VIO_CELLSIZE );
        }
    }
    else
    {
        if( pKShellData->usBaseLineOfVioBuf + m_vmi.row > KSHELL_SCROLLBACK_LINES ) // Scroll buf full ?
        {
            pBuf = ( PUSHORT )pKShellData->pVioBuf + m_vmi.row * m_vmi.col;
            memmove( pKShellData->pVioBuf, pBuf, ( KSHELL_SCROLLBACK_LINES + m_vmi.row - m_vmi.row ) * m_vmi.col * VIO_CELLSIZE );

            moveBaseLineOfVioBufTo( hwnd, KSHELL_SCROLLBACK_LINES );
        }
        else
            moveBaseLineOfVioBuf( hwnd, m_vmi.row );
    }

    for( y = usTopRow; y <= usBottomRow; y++ )
    {
        pBuf = ( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( y * m_vmi.col ) + usLeftCol;
        for( x = usLeftCol; x < usLeftCol + usCols; x++ )
            *pBuf++ = usCell;
    }

    if( pKShellData->ulKShellMode == KSM_NORMAL )
    {
        RECTL   rcl;

        rcl.xLeft = usLeftCol;
        rcl.yBottom = usBottomRow;
        rcl.xRight = usRightCol;
        rcl.yTop = usTopRow;
        convertVio2Win( &rcl );

        sendSetCursor( hwnd, FALSE );

        sendScrollWindow( hwnd, X_Vio2Win( usRightCol + 1 ) - X_Vio2Win( usRightCol + 1 - usCols ), 0, &rcl );

        sendSetCursor( hwnd, TRUE );
    }

}

static void vioSetAnsi( HWND hwnd, USHORT fAnsi )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    pKShellData->fAnsiEnabled = fAnsi;
}

static void vioGetAnsi( HWND hwnd, USHORT *pfAnsi )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    *pfAnsi = pKShellData->fAnsiEnabled;
}

#define MAKECELL( ch, pksd ) MAKEUSHORT(( ch ), ( pksd )->lFgColor | (( pksd )->lBgColor << 4 ))

// Process OSC collected in achOSC
static VOID processOSC( HWND hwnd )
{
    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    PCHAR pszCwd;

    pKShellData->achOSC[ pKShellData->lOSCLen ] = '\0';

    // ESC]7;CWD ESC\ : CWD reported by viosub. Let PM thread store it, so
    // that Ctrl+Shift+N processed by PM thread does not need synchronization
    if( strncmp( pKShellData->achOSC, "7;", 2 ) == 0 )
    {
        pszCwd = pKShellData->achOSC + 2;

        if( *pszCwd && ( pszCwd = strdup( pszCwd )) != NULL &&
            !WinPostMsg( hwnd, KSHELLM_SETCWD, MPFROMP( pszCwd ), 0 ))
            free( pszCwd );
    }

    // other OSCs are ignored
}

static VOID vioWrtTTY( HWND hwnd, PCH pch, USHORT usLen )
{
    // See aiColorTable of setAttr()
    static const int aiAnsiColorTable[] = {
        0,  // Black
        4,  // Red
        2,  // Green
        6,  // Yellow
        1,  // Blue
        5,  // Pink
        3,  // Cyan
        7,  // White
    };

    PKSHELLDATA pKShellData = WinQueryWindowPtr( hwnd, 0 );

    PUSHORT pBuf;
    int     x, y;
    int     xStart;
    int     nSpaces = 0;    // remaining spaces of a tab
    CHAR    chControl;
    RECTL   rcl;

    x = pKShellData->x;
    y = pKShellData->y;
    while( usLen > 0 || nSpaces > 0 )
    {
        if( pKShellData->fESC )
        {
            if( !pKShellData->fCSI && !pKShellData->fOSC )
            {
                // OSC is processed regardless of ANSI mode
                if( *pch == ']')
                {
                    pch++;
                    usLen--;

                    pKShellData->fOSC = TRUE;
                    pKShellData->fOSCESC = FALSE;
                    pKShellData->lOSCLen = 0;
                }
                else if( pKShellData->fAnsiEnabled && *pch == '[')
                {
                    pch++;
                    usLen--;

                    pKShellData->fCSI = TRUE;
                    memset( &pKShellData->alCSIParams[ 0 ], -1, sizeof( pKShellData->alCSIParams ));
                    pKShellData->lCSIParamIndex = 0;
                }
                else
                {
                    pKShellData->fESC = FALSE;

                    // ANSI is disabled, so ESC itself should be displayed
                    if( !pKShellData->fAnsiEnabled )
                        pKShellData->fESCGlyph = TRUE;
                }
            }

            while( pKShellData->fOSC && usLen > 0 )
            {
                CHAR ch = *pch;

                pch++;
                usLen--;

                if( pKShellData->fOSCESC )
                {
                    // ESC \ (ST) terminates OSC. ESC with other characters
                    // cancels OSC
                    pKShellData->fOSC = FALSE;
                    pKShellData->fESC = FALSE;

                    if( ch == '\\')
                        processOSC( hwnd );

                    break;
                }

                if( ch == '\x1b')
                    pKShellData->fOSCESC = TRUE;
                else if( pKShellData->lOSCLen < sizeof( pKShellData->achOSC ) - 1 )
                    pKShellData->achOSC[ pKShellData->lOSCLen++ ] = ch;
            }

            while( pKShellData->fCSI && usLen > 0 )
            {
                if( *pch >= '0' && *pch <= '9')
                {
                    if( pKShellData->lCSIParamIndex < MAX_CSI_PARAMS )
                    {
                        if( pKShellData->alCSIParams[ pKShellData->lCSIParamIndex ] == -1 )
                            pKShellData->alCSIParams[ pKShellData->lCSIParamIndex ] = 0;
                        pKShellData->alCSIParams[ pKShellData->lCSIParamIndex ] = pKShellData->alCSIParams[ pKShellData->lCSIParamIndex ] * 10 + *pch - '0';
                    }
                }
                else if( *pch == ';')
                    pKShellData->lCSIParamIndex++;
                else
                {
                    switch( *pch )
                    {
                        case 'A': // Cursor Up
                            // ESC[A == ESC[1A
                            y -= pKShellData->alCSIParams[ 0 ] < 1 ? 1 : pKShellData->alCSIParams[ 0 ];
                            if( y < 0 )
                                y = 0;
                            break;

                        case 'B': // Curosr Down
                            // ESC[B == ESC[1B
                            y += pKShellData->alCSIParams[ 0 ] < 1 ? 1 : pKShellData->alCSIParams[ 0 ];
                            if( y >= m_vmi.row )
                                y = m_vmi.row - 1;
                            break;

                        case 'C': // Cursor Forward
                            // ESC[C == ESC[1C
                            x += pKShellData->alCSIParams[ 0 ] < 1 ? 1 : pKShellData->alCSIParams[ 0 ];
                            if( x >= m_vmi.col )
                                x = m_vmi.col - 1;
                            break;

                        case 'D': // Curosr Back
                            // ESC[D == ESC[1D
                            x -= pKShellData->alCSIParams[ 0 ] < 1 ? 1 : pKShellData->alCSIParams[ 0 ];
                            if( x < 0 )
                                x = 0;
                            break;

                        case 'H': // Cursor Position
                        case 'f': // Horizontal Vertical Position
                        {
                            // ESC[H == ESC[1;1H
                            // ESC[10;H == ESC[10H == ESC[10;1H
                            // ESC[;10H == ESC[1;10H
                            int row = pKShellData->alCSIParams[ 0 ];
                            int col = pKShellData->alCSIParams[ 1 ];

                            if( row > m_vmi.row )
                                row = m_vmi.row;
                            if( row < 1 )
                                row = 1;
                            if( col > m_vmi.col )
                                col = m_vmi.col;
                            if( col < 1 )
                                col = 1;

                            if( row > 0 )
                                row--;
                            if( col > 0 )
                                col--;

                            x = col;
                            y = row;
                            break;
                        }

                        case 'J': // Erase in Display
                            // ESC[J == ESC[0J
                            if( pKShellData->alCSIParams[ 0 ] == 2 )
                            {
                                vioScrollUp( hwnd, 0, 0, m_vmi.row, m_vmi.col, m_vmi.row, MAKECELL( 0x00, pKShellData ));
                                x = 0;
                                y = 0;
                            }
                            break;

                        case 'K': // Erase in Line
                            // ESC[K == ESC[0K
                            if( pKShellData->alCSIParams[ 0 ] < 1 )
                            {
                                vioScrollRt( hwnd, y, x, y, m_vmi.col, m_vmi.col, MAKECELL( 0x00, pKShellData ));
                                clrCont( pKShellData->pbCont, y );
                            }
                            break;

                        case 'm': // Select Graphic Rendition
                        {
                            int i;
                            int attr;

                            // ESC[m == ESC[0m
                            if( pKShellData->alCSIParams[ 0 ] == -1 )
                                pKShellData->alCSIParams[ 0 ] = 0;

                            for( i = 0; i <= pKShellData->lCSIParamIndex; i++ )
                            {
                                attr = pKShellData->alCSIParams[ i ];

                                if( attr >= 30 && attr <= 37 )
                                    pKShellData->lFgColor = aiAnsiColorTable[ attr - 30 ];
                                else if( attr >= 40 && attr <= 47 )
                                    pKShellData->lBgColor = aiAnsiColorTable[ attr - 40 ];

                                switch( attr )
                                {
                                    case 0:     // Reset
                                        pKShellData->fIntensity = FALSE;
                                        pKShellData->fBlinking = FALSE;
                                        pKShellData->lFgColor = 7;
                                        pKShellData->lBgColor = 0;
                                        break;

                                    case 1:     // High intensity
                                        pKShellData->fIntensity = TRUE;
                                        break;

                                    case 5:     // Blinking
                                        pKShellData->fBlinking = TRUE;
                                        break;

                                    case 7:     // Reverse video
                                        pKShellData->lFgColor = 0;
                                        pKShellData->lBgColor = 7;
                                        break;

                                    case 8:     // Invisible
                                        pKShellData->lFgColor = 0;
                                        pKShellData->lBgColor = 0;
                                        break;

                                    case 2:     // Normal intensity
                                    default:    // Unsupported
                                        break;
                                }

                                if( pKShellData->fIntensity )
                                    pKShellData->lFgColor |= 8;
                                if( pKShellData->fBlinking )
                                    pKShellData->lBgColor |= 8;
                            }

                            break;
                        }

                        case 's': // Save Current Cursor Position
                            pKShellData->usSavedX = x;
                            pKShellData->usSavedY = y;
                            break;

                        case 'u': // Restore Saved Cursor Position
                            x = pKShellData->usSavedX;
                            y = pKShellData->usSavedY;
                            break;

                        case 'h': // Sett Video Mode
                        case 'l': // Reset Vide Mode
                        case 'p': // Set keyboard strings
                        case 'n': // Device Status Report
                        default:
                            // unsupported final byte or invalid byte
                            break;
                    }

                    pKShellData->fCSI = FALSE;
                    pKShellData->fESC = FALSE;
                }

                pch++;
                usLen--;
            }
        }

        pBuf = ( PUSHORT )getPtrOfVioBuf( pKShellData ) + ( y * m_vmi.col ) + x;

        xStart = x;
        chControl = 0;

        while( x < m_vmi.col &&
               ( usLen > 0 || nSpaces > 0 || pKShellData->fESCGlyph ))
        {
            // Like VIO, spaces of a tab continue on the next line
            if( nSpaces > 0 )
            {
                nSpaces--;

                *pBuf = MAKECELL( 0x20, pKShellData );

                x++;
                pBuf++;
                continue;
            }

            // ESC not followed by OSC in non-ANSI mode
            if( pKShellData->fESCGlyph )
            {
                pKShellData->fESCGlyph = FALSE;

                *pBuf = MAKECELL( '\x1b', pKShellData );

                x++;
                pBuf++;
                continue;
            }

            switch( *pch )
            {
                case '\a':  // Bell
                case '\b':  // Backspace
                case '\r':  // Carriage return
                case '\n':  // Line feed
                case '\x1b':// ESC, always check OSC
                    chControl = *pch;
                    break;

                case '\t':  // Horizontal tab
                    nSpaces = 8 - ( x & 7 );    // 8-char width aligned

                    pch++;
                    usLen--;
                    continue;

                default:
                    *pBuf = MAKECELL( *pch, pKShellData );
                    break;
            }

            pch++;
            usLen--;

            if( chControl )
                break;

            x++;
            pBuf++;
        }

        if( pKShellData->ulKShellMode == KSM_NORMAL )
        {
            rcl.xLeft = xStart;
            rcl.yBottom = rcl.yTop = y;
            rcl.xRight = x - 1;
            convertVio2Win( &rcl );
            sendUpdateWindow( hwnd, &rcl );
        }

        switch( chControl )
        {
            case '\a':  // Bell
                // FIXME
                // DosBeep( 440, 500 );
                break;

            case '\b':  // Backspace
                if( x > 0 )
                {
                    x--;
                }
                else if( y > 0 )
                {
                    x = m_vmi.col - 1;
                    y--;
                }
                break;

            case '\r':  // Carriage return
                x = 0;
                break;

            case '\n':  // Line feed
                y++;
                break;

            case '\x1b':    // ESC
                pKShellData->fESC = TRUE;
                break;

            default:
                if( x == m_vmi.col )
                {
                    setCont( pKShellData->pbCont, pKShellData->usBaseLineOfVioBuf + y );

                    x = 0;
                    y++;
                }
                break;
        }

        if( y == m_vmi.row )
        {
            vioScrollUp( hwnd, 0, 0, m_vmi.row, m_vmi.col, 1, MAKECELL( 0x00, pKShellData ));
            y--;
        }
    }

    vioSetCurPos( hwnd, y, x );
}

static VOID pipeThread( void *arg )
{
    HWND        hwnd = ( HWND )arg;

    CHAR szSem[ SEM_VIODMN_KSHELL_LEN ];
    HEV  hev = 0;

    USHORT usIndex;
    ULONG  cbActual;

    USHORT usPrevDepth = 0;
    USHORT hPrevMte = 0;

    HAB hab;
    HMQ hmq;

    // WinSendMsg() needs a message queue
    hab = WinInitialize( 0 );
    hmq = WinCreateMsgQueue( hab, 0 );

    strcpy( szSem, SEM_VIODMN_KSHELL_BASE );
    strcat( szSem, m_szPid );

    DosOpenEventSem( szSem, &hev );
    DosPostEventSem( hev );
    DosCloseEventSem( hev );

    do
    {
        DosConnectNPipe( m_hpipeVioSub );

        DosRead( m_hpipeVioSub, &usIndex, sizeof( USHORT ), &cbActual );

        switch( usIndex )
        {
            case VI_VIOGETBUF :
            {
                PVOID  LVBPtr;
                USHORT LVBLen;

                vioGetBuf( hwnd, &LVBPtr, &LVBLen );

                DosWrite( m_hpipeVioSub, &LVBPtr, sizeof( PVOID ), &cbActual );
                DosWrite( m_hpipeVioSub, &LVBLen, sizeof( USHORT ), &cbActual );

                // Read ACK
                DosRead( m_hpipeVioSub, &cbActual, sizeof( USHORT ), &cbActual );
                break;
            }

            case VI_VIOGETCURPOS :
            {
                USHORT usCol;
                USHORT usRow;

                vioGetCurPos( hwnd, &usRow, &usCol );

                DosWrite( m_hpipeVioSub, &usCol, sizeof( USHORT ), &cbActual );
                DosWrite( m_hpipeVioSub, &usRow, sizeof( USHORT ), &cbActual );

                // Read ACK
                DosRead( m_hpipeVioSub, &cbActual, sizeof( USHORT ), &cbActual );
                break;
            }

            case VI_VIOGETCURTYPE :
            {
                VIOCURSORINFO vci;

                vioGetCurType( hwnd, &vci );

                DosWrite( m_hpipeVioSub, &vci, sizeof( VIOCURSORINFO ), &cbActual );

                // Read ACK
                DosRead( m_hpipeVioSub, &cbActual, sizeof( USHORT ), &cbActual );
                break;
            }

            case VI_VIOGETMODE :
            {
                USHORT usDepth;
                USHORT hMte;
                VIOMODEINFO vmi;

                DosRead( m_hpipeVioSub, &usDepth, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &hMte, sizeof( USHORT ), &cbActual );

                if( usDepth != usPrevDepth || hMte != hPrevMte )
                {
                    usPrevDepth = usDepth;
                    hPrevMte = hMte;

                    WinPostMsg( hwnd, KSHELLM_SETPROCINFO, MPFROMLONG( usDepth ), MPFROMLONG( hMte ));
                }

                vioGetMode( hwnd, &vmi );

                DosWrite( m_hpipeVioSub, &vmi, sizeof( VIOMODEINFO ), &cbActual );

                // Read ACK
                DosRead( m_hpipeVioSub, &cbActual, sizeof( USHORT ), &cbActual );
                break;
            }

            case VI_VIOSHOWBUF :
            {
                USHORT  usOfs;
                USHORT  usLen;

                DosRead( m_hpipeVioSub, &usOfs, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usLen, sizeof( USHORT ), &cbActual );

                vioShowBuf( hwnd, usOfs, usLen );
                break;
            }

            case VI_VIOSETCURPOS :
            {
                USHORT usCol;
                USHORT usRow;

                DosRead( m_hpipeVioSub, &usCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usRow, sizeof( USHORT ), &cbActual );

                vioSetCurPos( hwnd, usRow, usCol );
                break;
            }

            case VI_VIOSETCURTYPE :
            {
                VIOCURSORINFO vci;

                DosRead( m_hpipeVioSub, &vci, sizeof( VIOCURSORINFO ), &cbActual );

                vioSetCurType( hwnd, &vci );
                break;
            }

            case VI_VIOSETMODE :
            {
                VIOMODEINFO vmi;

                DosRead( m_hpipeVioSub, &vmi, sizeof( VIOMODEINFO ), &cbActual );

                vioSetMode( hwnd, &vmi );
                break;
            }

            case VI_VIOREADCHARSTR :
            {
                USHORT  usCol;
                USHORT  usRow;
                USHORT  usLen;
                PCH     pchChar;

                DosRead( m_hpipeVioSub, &usCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usRow, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usLen, sizeof( USHORT ), &cbActual );

                pchChar = malloc( usLen );

                vioReadCharStr( hwnd, pchChar, &usLen, usRow, usCol );

                DosWrite( m_hpipeVioSub, &usLen, sizeof( USHORT ), &cbActual );
                DosWrite( m_hpipeVioSub, pchChar, usLen, &cbActual );

                // Read ACK
                DosRead( m_hpipeVioSub, &cbActual, sizeof( USHORT ), &cbActual );

                free( pchChar );

                break;
            }

            case VI_VIOREADCELLSTR :
            {
                USHORT  usCol;
                USHORT  usRow;
                USHORT  usLen;
                PUSHORT pusCell;

                DosRead( m_hpipeVioSub, &usCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usRow, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usLen, sizeof( USHORT ), &cbActual );

                pusCell = malloc( usLen );

                vioReadCellStr( hwnd, pusCell, &usLen, usRow, usCol );

                DosWrite( m_hpipeVioSub, &usLen, sizeof( USHORT ), &cbActual );
                DosWrite( m_hpipeVioSub, pusCell, usLen, &cbActual );

                // Read ACK
                DosRead( m_hpipeVioSub, &cbActual, sizeof( USHORT ), &cbActual );

                free( pusCell );

                break;
            }

            case VI_VIOWRTNCHAR :
            {
                USHORT  usCol;
                USHORT  usRow;
                USHORT  usTimes;
                CHAR    ch;

                DosRead( m_hpipeVioSub, &usCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usRow, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usTimes, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &ch, sizeof( CHAR ), &cbActual );

                vioWrtNChar( hwnd, ch, usTimes, usRow, usCol );
                break;
            }

            case VI_VIOWRTNATTR :
            {
                USHORT  usCol;
                USHORT  usRow;
                USHORT  usTimes;
                BYTE    bAttr;

                DosRead( m_hpipeVioSub, &usCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usRow, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usTimes, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &bAttr, sizeof( BYTE ), &cbActual );

                vioWrtNAttr( hwnd, bAttr, usTimes, usRow, usCol );
                break;
            }

            case VI_VIOWRTNCELL :
            {
                USHORT  usCol;
                USHORT  usRow;
                USHORT  usTimes;
                USHORT  usCell;

                DosRead( m_hpipeVioSub, &usCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usRow, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usTimes, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usCell, sizeof( BYTE ) * VIO_CELLSIZE, &cbActual );

                vioWrtNCell( hwnd, usCell, usTimes, usRow, usCol );
                break;
            }

            case VI_VIOWRTCHARSTR :
            {
                USHORT  usCol;
                USHORT  usRow;
                USHORT  usLen;
                PCH     pchCharStr;

                DosRead( m_hpipeVioSub, &usCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usRow, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usLen, sizeof( USHORT ), &cbActual );

                pchCharStr = malloc( usLen );
                DosRead( m_hpipeVioSub, pchCharStr, usLen, &cbActual );

                vioWrtCharStr( hwnd, pchCharStr, usLen, usRow, usCol );

                free( pchCharStr );
                break;
            }

            case VI_VIOWRTCHARSTRATT :
            {
                BYTE    bAttr;
                USHORT  usCol;
                USHORT  usRow;
                USHORT  usLen;
                PCH     pchCharStr;

                DosRead( m_hpipeVioSub, &bAttr, sizeof( BYTE ), &cbActual );
                DosRead( m_hpipeVioSub, &usCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usRow, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usLen, sizeof( USHORT ), &cbActual );

                pchCharStr = malloc( usLen );
                DosRead( m_hpipeVioSub, pchCharStr, usLen, &cbActual );

                vioWrtCharStrAtt( hwnd, pchCharStr, usLen, usRow, usCol, bAttr );

                free( pchCharStr );
                break;
            }

            case VI_VIOWRTCELLSTR :
            {
                USHORT  usCol;
                USHORT  usRow;
                USHORT  usLen;
                PUSHORT pusCellStr;

                DosRead( m_hpipeVioSub, &usCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usRow, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usLen, sizeof( USHORT ), &cbActual );

                pusCellStr = malloc( usLen );
                DosRead( m_hpipeVioSub, pusCellStr, usLen, &cbActual );

                vioWrtCellStr( hwnd, pusCellStr, usLen, usRow, usCol );

                free( pusCellStr );
                break;
            }

            case VI_VIOWRTTTY :
            {
                USHORT  usDepth;
                USHORT  hMte;
                USHORT  usLen;
                PCH     pchCharStr;

                DosRead( m_hpipeVioSub, &usDepth, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &hMte, sizeof( USHORT ), &cbActual );

                if( usDepth != usPrevDepth || hMte != hPrevMte )
                {
                    usPrevDepth = usDepth;
                    hPrevMte = hMte;

                    WinPostMsg( hwnd, KSHELLM_SETPROCINFO, MPFROMLONG( usDepth ), MPFROMLONG( hMte ));
                }

                DosRead( m_hpipeVioSub, &usLen, sizeof( USHORT ), &cbActual );

                pchCharStr = malloc( usLen );
                DosRead( m_hpipeVioSub, pchCharStr, usLen, &cbActual );

                vioWrtTTY( hwnd, pchCharStr, usLen );

                free( pchCharStr );
                break;
            }

            case VI_VIOSCROLLUP :
            {
                USHORT  usCell;
                USHORT  usLines;
                USHORT  usRightCol;
                USHORT  usBottomRow;
                USHORT  usLeftCol;
                USHORT  usTopRow;

                DosRead( m_hpipeVioSub, &usCell, sizeof( BYTE ) * 2, &cbActual );
                DosRead( m_hpipeVioSub, &usLines, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usRightCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usBottomRow, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usLeftCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usTopRow, sizeof( USHORT ), &cbActual );

                vioScrollUp( hwnd, usTopRow, usLeftCol, usBottomRow, usRightCol, usLines, usCell );
                break;

            }

            case VI_VIOSCROLLDN :
            {
                USHORT  usCell;
                USHORT  usLines;
                USHORT  usRightCol;
                USHORT  usBottomRow;
                USHORT  usLeftCol;
                USHORT  usTopRow;

                DosRead( m_hpipeVioSub, &usCell, sizeof( BYTE ) * 2, &cbActual );
                DosRead( m_hpipeVioSub, &usLines, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usRightCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usBottomRow, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usLeftCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usTopRow, sizeof( USHORT ), &cbActual );

                vioScrollDn( hwnd, usTopRow, usLeftCol, usBottomRow, usRightCol, usLines, usCell );
                break;
            }

            case VI_VIOSCROLLLF :
            {
                USHORT  usCell;
                USHORT  usCols;
                USHORT  usRightCol;
                USHORT  usBottomRow;
                USHORT  usLeftCol;
                USHORT  usTopRow;

                DosRead( m_hpipeVioSub, &usCell, sizeof( BYTE ) * 2, &cbActual );
                DosRead( m_hpipeVioSub, &usCols, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usRightCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usBottomRow, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usLeftCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usTopRow, sizeof( USHORT ), &cbActual );

                vioScrollLf( hwnd, usTopRow, usLeftCol, usBottomRow, usRightCol, usCols, usCell );
                break;
            }

            case VI_VIOSCROLLRT :
            {
                USHORT  usCell;
                USHORT  usCols;
                USHORT  usRightCol;
                USHORT  usBottomRow;
                USHORT  usLeftCol;
                USHORT  usTopRow;

                DosRead( m_hpipeVioSub, &usCell, sizeof( BYTE ) * 2, &cbActual );
                DosRead( m_hpipeVioSub, &usCols, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usRightCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usBottomRow, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usLeftCol, sizeof( USHORT ), &cbActual );
                DosRead( m_hpipeVioSub, &usTopRow, sizeof( USHORT ), &cbActual );

                vioScrollRt( hwnd, usTopRow, usLeftCol, usBottomRow, usRightCol, usCols, usCell );
                break;
            }

            case VI_VIOSETANSI :
            {
                USHORT fAnsi;

                DosRead( m_hpipeVioSub, &fAnsi, sizeof( fAnsi ), &cbActual );

                vioSetAnsi( hwnd, fAnsi );
                break;
            }

            case VI_VIOGETANSI:
            {
                USHORT fAnsi;

                vioGetAnsi( hwnd, &fAnsi );

                DosWrite( m_hpipeVioSub, &fAnsi, sizeof( fAnsi ), &cbActual );

                // Read ACK
                DosRead( m_hpipeVioSub, &cbActual, sizeof( cbActual ), &cbActual );
                break;
            }

            //case VI_VIOPOPUP :
            //case VI_VIOENDPOPUP :

        }

        // send acknowledge
        //DosWrite( m_hpipeVioSub, &usIndex, sizeof( USHORT ), &cbActual );

        DosDisConnectNPipe( m_hpipeVioSub );
    } while( usIndex != ( USHORT )-1 );

    WinPostMsg( hwnd, WM_QUIT, 0, 0 );

    WinDestroyMsgQueue( hmq );
    WinTerminate( hab );
}

VOID initPipeThreadForVioSub( HWND hwnd )
{
    CHAR szName[ PIPE_KSHELL_VIOSUB_LEN ];

    strcpy( szName, PIPE_KSHELL_VIOSUB_BASE );
    _ultoa( m_ulSGID, szName + strlen( szName ), 16 );

    DosCreateNPipe( szName,
                    &m_hpipeVioSub,
                    NP_ACCESS_DUPLEX | NP_NOINHERIT,
                    NP_WAIT | NP_TYPE_MESSAGE | NP_READMODE_MESSAGE | 0x01,
                    32768,
                    32768,
                    0 );

    m_tidPipeThread = _beginthread( pipeThread, NULL, 32768, ( void * )hwnd );
}

VOID donePipeThreadForVioSub( VOID )
{
    QMSG qm;
    ULONG rc;

    callVioDmn( MSG_QUIT );

    // The pipe thread may be sending a message to the PM thread. Process
    // the sent messages while waiting for it.
    while(( rc = DosWaitThread( &m_tidPipeThread, DCWW_NOWAIT )) == ERROR_THREAD_NOT_TERMINATED ||
          rc == ERROR_INTERRUPT )
    {
        WinPeekMsg( m_hab, &qm, NULLHANDLE, 0, 0, PM_NOREMOVE );
        DosSleep( 1 );
    }

    DosClose( m_hpipeVioSub );
}
