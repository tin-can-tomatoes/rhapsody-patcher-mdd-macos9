/*
 * Rhapsody MDD Patcher: Mac OS 9 front end.
 * Finds a disk written from the Rhapsody 1.2v3 image through the ATA Manager
 * and applies or removes the MDD patches, using the portable logic in core.c
 * (rhapsody-patcher-common, kept in common/).
 *
 * Scans and patches run in a cooperative Thread Manager thread (the worker), so
 * that the window stays live meanwhile; see "Background work" below.
 */
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <MacTypes.h>
#include <Quickdraw.h>
#include <Fonts.h>
#include <Windows.h>
#include <Menus.h>
#include <TextEdit.h>
#include <Dialogs.h>
#include <Events.h>
#include <Controls.h>
#include <ControlDefinitions.h>
#include <ToolUtils.h>
#include <Devices.h>
#include <Files.h>
#include <Folders.h>
#include <Appearance.h>
#include <Sound.h>
#include <ATA.h>
#include <Gestalt.h>
#include <Processes.h>
#include <Threads.h>
#include "core.h"

#define APP_VERSION "0.8"

enum { ROW_CLOCK = 0, ROW_BOOTX, ROW_RAGE, ROW_MODE, ROW_NVRAM, ROW_ATI, NROWS };
enum { kAppleMenu = 128, kFileMenu = 129, kPatchMenu = 130 };
enum { kRefRescan = 100, kRefQuit = 101, kRefBar = 102 };

static const char *kRowTitle[NROWS] = {
    "Kernel clock fix (CPUs faster than 1.07 GHz)",
    "Boot loader: MDD support and startup picker",
    "Rage 128 driver with 1920 x 1080 for Rhapsody",
    "Kernel: offer 1920 x 1080 in the Monitors list",
    "Kernel: find NVRAM areas early (saved resolution)",
    "Mac OS 9 ATI driver: standard 1920 x 1080 timing"
};
/* What each row writes, for the progress line ("Writing the Rage 128 driver..."). */
static const char *kRowNoun[NROWS] = {
    "the kernel clock fix", "the boot loader header", "the Rage 128 driver",
    "the kernel's 1920 x 1080 entry", "the kernel's NVRAM change", "ATI Driver Update"
};
/* Sectors each row reads and writes through core when it changes the disk (measured
 * with the host tools on the owner's disk image: 5 per kernel word, about 5 times the
 * size of the boot loader header or driver file, plus the backup read). Only used to
 * scale the progress bar. */
static const u32 kRowSectors[NROWS] = { 25, 130, 830, 10, 5, 0 };
/* Sectors a scan reads: the whole kernel (checked by MD5) and about 250 more. */
#define SCAN_SECTORS (KERNEL_SIZE / 512 + 250)

static const char kRageBackupName[] = "ATYRage_ndrv backup";
static const char kBootxBackupName[] = "BootX header backup";   /* Apple's original boot loader header */
static const char kBootxPrevName[]   = "BootX header previous"; /* the v2 or v3 header, saved before updating it */

/* Rows are 44 pixels apart from y = 64; two message lines and the Rescan/Quit buttons below.
 * While an operation runs, the message lines give way to a status line and a progress bar. */
#define WIN_HEIGHT (64 + NROWS * 44 + 80)
#define MSG_V      (64 + NROWS * 44 + 8)      /* baseline of the first message line */

static WindowPtr     gWin;
static ControlHandle gRowBtn[NROWS], gRescanBtn, gQuitBtn;
static ControlHandle gBar;                 /* Appearance Manager progress bar, or NULL: drawn with QuickDraw */
static int           gRowState[NROWS];
static int           gHaveDisk, gAtiFound, gDone;
static int           gArmed = -1;          /* row waiting for its Confirm click, or -1 */
static OSErr         gLastAtaErr;          /* last error the ATA Manager returned */
static OSErr         gLastFileErr;         /* last File Manager error on the ATI file */
static Disk          gDisk;
static Rhap          gRhap;                /* where the patch targets are on gDisk */
static UInt32        gDevID;
static char          gDiskLine[160];
static char          gMsg[2][200];
static u8            gBootxBackup[BOOTX_HEADER_SIZE];
static u8            gBootxPrev[BOOTX_HEADER_SIZE];
static int           gBootxSaveFailed;     /* the last boot loader apply could not save its backup */
static int           gBootxUndoPrev;       /* the last boot loader undo wrote the previous header: its BOOTX_V_*, else 0 */

/* What the window shows for the disk and the rows. The worker changes the variables above
 * while it scans; the window keeps showing these copies, taken when nothing was running. */
static int           gShowState[NROWS], gShowHaveDisk, gShowAtiFound;
static char          gShowDiskLine[160];

/* Background work (see "Background work" below). gBusy is set and cleared by the main
 * thread only; gJobDone is set by the worker as the last thing it does. */
static volatile int  gBusy, gJobDone;
static int           gJobRow;              /* row being changed, or -1 for a scan */
static int           gInWorker;            /* the job runs in the worker thread (not on the main thread) */
static int           gQuitRefused;         /* a Quit came while the job ran */
enum { PH_OTHER, PH_LOCATE, PH_CHANGE };
static int           gPhase;               /* what the disk reads are for, to name them */
static char          gStatus[120];         /* status line; written by the worker, drawn by the main thread */
static char          gShownStatus[120];    /* status line as last drawn */
static u32           gProgBase, gProgTotal, gWrittenBase;   /* sector counts at the start; expected count */
static short         gShownBar = -1;       /* bar value last drawn, 0..1000 */
static unsigned long gLastYield, gLastDraw;
static int           gWatchShown;          /* the watch cursor is set */

/* ---------- small helpers ---------- */

static void c2p(const char *c, Str255 p)
{
    size_t n = strlen(c);
    if (n > 255) n = 255;
    p[0] = (unsigned char)n;
    memcpy(p + 1, c, n);
}

static void LogLine(const char *s)
{
    FILE *f = fopen("Rhapsody Patcher Log.txt", "a");
    if (f) { fprintf(f, "%s\n", s); fclose(f); }
}

static void Logf(const char *fmt, ...)
{
    char line[300];
    va_list ap;
    va_start(ap, fmt);
    vsprintf(line, fmt, ap);
    va_end(ap);
    LogLine(line);
}

static void SetMsg(const char *a, const char *b)
{
    strncpy(gMsg[0], a ? a : "", sizeof(gMsg[0]) - 1);
    strncpy(gMsg[1], b ? b : "", sizeof(gMsg[1]) - 1);
    if (a && *a) LogLine(a);
    if (b && *b) LogLine(b);
}

static void DrawC(short h, short v, const char *s)
{
    MoveTo(h, v);
    DrawText(s, 0, (short)strlen(s));
}

/* ---------- ATA Manager disk back end ---------- */

static OSErr AtaRW(UInt32 devID, UInt32 lba, UInt32 count, UInt8 *buf, Boolean isWrite)
{
    ataIOPB pb;
    memset(&pb, 0, sizeof(pb));
    pb.ataPBVers = kATAPBVers1;
    pb.ataPBFunctionCode = kATAMgrExecIO;
    pb.ataPBFlags = (isWrite ? mATAFlagIOWrite : mATAFlagIORead) | mATAFlagUseConfigSpeed | mATAFlagTFRead;
    pb.ataPBDeviceID = devID;
    pb.ataPBTimeOut = 10000;
    pb.ataPBLogicalBlockSize = 512;
    pb.ataPBBuffer = buf;
    pb.ataPBByteCount = 512UL * count;
    pb.ataPBTaskFile.ataTFCount = (UInt8)count;
    pb.ataPBTaskFile.ataTFSector = (UInt8)(lba & 0xFF);
    pb.ataPBTaskFile.ataTFCylinder = (UInt16)((lba >> 8) & 0xFFFF);
    pb.ataPBTaskFile.ataTFSDH = (UInt8)(0xE0 | (((devID >> 8) & 1) << 4) | ((lba >> 24) & 0x0F));
    pb.ataPBTaskFile.ataTFCommand = isWrite ? kATAcmdWrite : kATAcmdRead;
    {
        OSErr err = ataManager((ataPB *)&pb);
        if (err != noErr) {
            gLastAtaErr = err;
            Logf("ATA %s failed: error %d, device 0x%lx, sector %lu, count %lu",
                 isWrite ? "write" : "read", (int)err, (unsigned long)devID, (unsigned long)lba, (unsigned long)count);
        }
        return err;
    }
}

/* Sector numbers are sent as 28-bit LBA: refuse anything at or beyond 2^28 (128 GB). */
#define LBA28_LIMIT 0x10000000UL

static int MacDiskRead(Disk *d, u32 lba, u32 count, u8 *buf)
{
    (void)d;
    if (count == 0 || count > 255) return 1;
    if (lba >= LBA28_LIMIT || count > LBA28_LIMIT - lba) return 1;
    return AtaRW(gDevID, lba, count, buf, false) == noErr ? 0 : 1;
}

static int MacDiskWrite(Disk *d, u32 lba, u32 count, const u8 *buf)
{
    (void)d;
    if (count == 0 || count > 255) return 1;
    if (lba >= LBA28_LIMIT || count > LBA28_LIMIT - lba) return 1;
    if (lba < 64) return 1;              /* never touch the partition map */
    return AtaRW(gDevID, lba, count, (UInt8 *)buf, true) == noErr ? 0 : 1;
}

static OSErr AtaIdentify(UInt32 devID, UInt8 *buf)
{
    ataIdentify pb;
    memset(&pb, 0, sizeof(pb));
    pb.ataPBVers = kATAPBVers1;
    pb.ataPBFunctionCode = kATAMgrDriveIdentify;
    pb.ataPBFlags = mATAFlagIORead | mATAFlagUseConfigSpeed;
    pb.ataPBDeviceID = devID;
    pb.ataPBTimeOut = 5000;
    pb.ataPBBuffer = buf;
    return ataManager((ataPB *)&pb);
}

static void DrawContents(void);

static void SetStatus(const char *s)
{
    size_t n = strlen(s);
    if (n > sizeof(gStatus) - 1) n = sizeof(gStatus) - 1;
    memcpy(gStatus, s, n);
    gStatus[n] = 0;
}

/* Finds the first ATA disk holding a Rhapsody system and locates the patch targets on it
 * (partition map, UFS, HFS booter): this reads a few thousand sectors, mostly to check
 * the whole kernel file. Runs in the worker: it draws nothing. */
static void FindRhapsodyDisk(void)
{
    static UInt8 ident[512];
    static char refused[200];
    UInt32 bus, dev;
    int i;
    gHaveDisk = 0;
    refused[0] = 0;
    gDisk.read = MacDiskRead; gDisk.write = MacDiskWrite; gDisk.ctx = NULL;
    strcpy(gDiskLine, "Looking for the Rhapsody disk and its system files...");
    for (bus = 0; bus < 8 && !gHaveDisk; bus++) {
        for (dev = 0; dev < 2 && !gHaveDisk; dev++) {
            char model[41], st[120];
            UInt32 id = (dev << 8) | bus;
            u32 before;
            int err;
            if (AtaIdentify(id, ident) != noErr) continue;
            gDevID = id;
            memcpy(model, ident + 54, 40); model[40] = 0;
            for (i = 39; i >= 0 && model[i] == ' '; i--) model[i] = 0;
            sprintf(st, "Reading %.40s (ATA bus %lu, device %lu)\311", model, (unsigned long)bus, (unsigned long)dev);
            SetStatus(st);
            before = disk_sectors_read;
            gPhase = PH_LOCATE;
            err = rhap_locate(&gRhap, &gDisk);
            gPhase = PH_OTHER;
            if (err != E_OK) {
                Logf("scan: ATA bus %lu, device %lu (%s): %s", (unsigned long)bus, (unsigned long)dev, model, gRhap.msg);
                if (strstr(gRhap.msg, "no Apple partition map") == NULL &&
                    strstr(gRhap.msg, "no Apple_Boot and no Apple_Rhapsody_UFS") == NULL)
                    sprintf(refused, "%.40s: %.150s", model, gRhap.msg);
                continue;
            }
            sprintf(gDiskLine, "Rhapsody disk: %s (ATA bus %lu, device %lu)", model, (unsigned long)bus, (unsigned long)dev);
            Logf("scan: %s", gDiskLine);
            for (i = 0; i < RHAP_NINFO; i++) if (gRhap.info[i][0]) Logf("scan:   %s", gRhap.info[i]);
            Logf("scan:   %lu sectors read to locate the patch targets", (unsigned long)(disk_sectors_read - before));
            gHaveDisk = 1;
        }
    }
    if (!gHaveDisk) {
        strcpy(gDiskLine, "No disk with a Rhapsody 1.2v3 system was found.");
        if (refused[0]) SetMsg(refused, "");
    }
}

/* ---------- Mac OS 9 "ATI Driver Update" file ---------- */

static OSErr OpenAtiFile(SInt8 perm, short *refNum)
{
    short vRef; long dirID; FSSpec spec; long eof; OSErr err;
    err = FindFolder(kOnSystemDisk, kExtensionFolderType, kDontCreateFolder, &vRef, &dirID);
    if (err == noErr) err = FSMakeFSSpec(vRef, dirID, "\pATI Driver Update", &spec);
    if (err == noErr) err = FSpOpenDF(&spec, perm, refNum);
    if (err == noErr) {
        err = GetEOF(*refNum, &eof);
        if (err == noErr && (unsigned long)eof != ATI_FILE_SIZE) err = paramErr;
        if (err) FSClose(*refNum);
    }
    gLastFileErr = err;
    return err;
}

static int AtiReadState(void)
{
    short ref; u8 b[ATI_NSITES]; int i;
    gAtiFound = 0;
    if (OpenAtiFile(fsRdPerm, &ref) != noErr) return ST_UNKNOWN;
    gAtiFound = 1;
    for (i = 0; i < ATI_NSITES; i++) {
        long n = 1;
        if (SetFPos(ref, fsFromStart, (long)kAtiSiteOffset[i]) != noErr || FSRead(ref, &n, &b[i]) != noErr) { FSClose(ref); return ST_ERROR; }
    }
    FSClose(ref);
    return ati_state(b);
}

static int AtiApply(int undo)
{
    short ref; int i, st = AtiReadState();
    if (st != ST_ORIGINAL && st != ST_PATCHED) return E_UNEXPECTED;
    if ((st == ST_PATCHED) != (undo != 0)) return E_OK;
    if (OpenAtiFile(fsRdWrPerm, &ref) != noErr) return E_IO;
    for (i = 0; i < ATI_NSITES; i++) {
        long n = 1; u8 v = undo ? kAtiSiteOrig[i] : kAtiSiteNew[i];
        if (SetFPos(ref, fsFromStart, (long)kAtiSiteOffset[i]) != noErr || FSWrite(ref, &n, &v) != noErr) { FSClose(ref); return E_IO; }
    }
    FSClose(ref);
    return AtiReadState() == (undo ? ST_ORIGINAL : ST_PATCHED) ? E_OK : E_VERIFY;
}

static int ReadAtiDriver(u8 *driver)
{
    short ref; long n = RAGE_DRIVER_SIZE; OSErr err;
    if (OpenAtiFile(fsRdPerm, &ref) != noErr) return E_BADSOURCE;
    err = SetFPos(ref, fsFromStart, (long)ATI_DRIVER_OFFSET);
    if (err == noErr) err = FSRead(ref, &n, driver);
    FSClose(ref);
    if (err != noErr || (unsigned long)n != RAGE_DRIVER_SIZE) return E_BADSOURCE;
    return rage_prepare(driver);
}

/* ---------- state and actions ---------- */

/* Reads the boot loader backup file. Returns it only if it is Apple's original header. */
static const u8 *LoadBootxBackup(void)
{
    FILE *f = fopen(kBootxBackupName, "rb");
    size_t n = f ? fread(gBootxBackup, 1, BOOTX_HEADER_SIZE, f) : 0;
    if (f) fclose(f);
    return (n == BOOTX_HEADER_SIZE && bootx_is_original(gBootxBackup)) ? gBootxBackup : NULL;
}

/* Reads the "previous" file: only the earlier patched headers v2 and v3 are accepted. */
static const u8 *LoadBootxPrev(void)
{
    FILE *f = fopen(kBootxPrevName, "rb");
    size_t n = f ? fread(gBootxPrev, 1, BOOTX_HEADER_SIZE, f) : 0;
    if (f) fclose(f);
    return (n == BOOTX_HEADER_SIZE && bootx_earlier_version(gBootxPrev) != BOOTX_V_UNKNOWN) ? gBootxPrev : NULL;
}

static const char *EarlierName(int v) { return v == BOOTX_V_V3 ? "v3" : v == BOOTX_V_V2 ? "v2" : "?"; }

/* Writes a header file next to the app and reads it back through check. */
static int SaveHeader(const char *name, const u8 *h, const u8 *(*check)(void))
{
    int err = E_OK;
    FILE *f = fopen(name, "wb");
    if (!f || fwrite(h, 1, BOOTX_HEADER_SIZE, f) != BOOTX_HEADER_SIZE) err = E_IO;
    if (f && fclose(f) != 0) err = E_IO;
    if (err == E_OK && check() == NULL) err = E_IO;
    if (err) { gBootxSaveFailed = 1; Logf("could not save \"%s\"; nothing was written to the disk", name); }
    return err;
}

/* Before applying the boot loader patch to an original disk, Apple's original header
 * is saved next to the app (undo needs it unless the app has it built in); before
 * updating an earlier patched header (v2 or v3), that header is saved as "previous", so
 * that it can be put back (a previous file holding that same version is kept). A valid
 * backup file that is already there is kept. Undo of the current header writes the
 * original, or, when no original is available, the previous v2 or v3 header. */
static int BootxApply(int undo)
{
    gBootxSaveFailed = 0;
    gBootxUndoPrev = 0;
    if (!undo && (bootx_version(&gRhap) == BOOTX_V_V2 || bootx_version(&gRhap) == BOOTX_V_V3) &&
        (LoadBootxPrev() == NULL || bootx_earlier_version(gBootxPrev) != bootx_version(&gRhap))) {
        static u8 prev[BOOTX_HEADER_SIZE];
        int v = bootx_version(&gRhap);
        int err = bootx_read_header(&gRhap, prev);
        if (err) return err;
        if (bootx_earlier_version(prev) != v) return E_UNEXPECTED;
        if (SaveHeader(kBootxPrevName, prev, LoadBootxPrev)) return E_IO;
        Logf("saved the previous boot loader header (%s) to \"%s\"", EarlierName(v), kBootxPrevName);
    }
    if (undo && bootx_version(&gRhap) == BOOTX_V_CURRENT &&
        bootx_undo_source(LoadBootxBackup(), LoadBootxPrev()) == BOOTX_UNDO_PREVIOUS) {
        gBootxUndoPrev = bootx_earlier_version(gBootxPrev);
        Logf("no original header available: undo puts back the previous header (%s) from \"%s\"",
             EarlierName(gBootxUndoPrev), kBootxPrevName);
    }
    if (!undo && gRowState[ROW_BOOTX] == ST_ORIGINAL && LoadBootxBackup() == NULL) {
        static u8 orig[BOOTX_HEADER_SIZE];
        int err = bootx_read_header(&gRhap, orig);
        if (err) return err;
        if (!bootx_is_original(orig)) return E_UNEXPECTED;
        if (SaveHeader(kBootxBackupName, orig, LoadBootxBackup)) return E_IO;
        Logf("saved Apple's original boot loader header to \"%s\"", kBootxBackupName);
    }
    return bootx_apply(&gRhap, undo, LoadBootxBackup(), LoadBootxPrev());
}

static int Actionable(int st) { return st == ST_ORIGINAL || st == ST_PATCHED || st == ST_OLDPATCH; }

static const char *ActionName(int st)
{
    return st == ST_ORIGINAL ? "Apply" : st == ST_PATCHED ? "Undo" : st == ST_OLDPATCH ? "Update" : "-";
}

/* What the window shows for the disk and the rows: copied from the scan's results when
 * nothing is running (the worker changes those while it works). */
static void TakeShown(void)
{
    memcpy(gShowState, gRowState, sizeof(gShowState));
    gShowHaveDisk = gHaveDisk;
    gShowAtiFound = gAtiFound;
    strcpy(gShowDiskLine, gDiskLine);
}

static void Refresh(void)
{
    int i;
    SetPort(gWin);
    if (!gBusy) TakeShown();
    for (i = 0; i < NROWS; i++) {
        Str255 p;
        int st = gShowState[i];
        c2p(i == gArmed ? "Confirm" : ActionName(st), p);
        SetControlTitle(gRowBtn[i], p);
        HiliteControl(gRowBtn[i], !gBusy && Actionable(st) ? 0 : 255);
    }
    DrawContents();
    ValidRect(&gWin->portRect);
}

/* Reads the state of every row (the worker's part of a scan). */
static void Rescan(void)
{
    int i;
    FindRhapsodyDisk();
    for (i = 0; i < NROWS; i++) gRowState[i] = ST_UNKNOWN;
    if (gHaveDisk) {
        SetStatus("Reading the state of each patch\311");
        gRowState[ROW_CLOCK] = clock_state(&gRhap);
        gRowState[ROW_BOOTX] = bootx_state(&gRhap, LoadBootxBackup());
        gRowState[ROW_RAGE]  = rage_state(&gRhap);
        gRowState[ROW_MODE]  = mode1080_state(&gRhap);
        gRowState[ROW_NVRAM] = nvram_state(&gRhap);
    }
    SetStatus("Reading ATI Driver Update\311");
    gRowState[ROW_ATI] = AtiReadState();
    if (!gHaveDisk) Logf("scan: %s", gDiskLine);
    for (i = 0; i < NROWS; i++) Logf("scan:   %s -> %s", kRowTitle[i], state_name(gRowState[i]));
    if (!gAtiFound) Logf("scan:   ATI Driver Update could not be opened (file error %d)", (int)gLastFileErr);
}

static int RageApply(int undo)
{
    u8 *buf = (u8 *)malloc(RAGE_FILE_SIZE);
    int err;
    if (!buf) return E_IO;
    if (undo) {
        FILE *f = fopen(kRageBackupName, "rb");
        size_t n = f ? fread(buf, 1, RAGE_FILE_SIZE, f) : 0;
        if (f) fclose(f);
        err = (n == RAGE_FILE_SIZE) ? rage_restore(&gRhap, buf) : E_NOBACKUP;
    } else {
        err = E_OK;
        if (gRowState[ROW_RAGE] == ST_ORIGINAL) {             /* keep the original for undo */
            err = rage_read_file(&gRhap, buf);
            if (err == E_OK && rage_is_original(buf)) {
                FILE *f = fopen(kRageBackupName, "wb");
                if (!f || fwrite(buf, 1, RAGE_FILE_SIZE, f) != RAGE_FILE_SIZE) err = E_IO;
                if (f) fclose(f);
            } else if (err == E_OK) err = E_UNEXPECTED;
        }
        if (err == E_OK) err = ReadAtiDriver(buf);
        if (err == E_OK) err = rage_install(&gRhap, buf);
    }
    free(buf);
    return err;
}

/* Carries out a confirmed row and scans again (the worker's part of a row command). */
static void DoRow(int row)
{
    char line[200], detail[200], st[120];
    int state = gRowState[row], undo = (state == ST_PATCHED), err;
    Logf("%s \"%s\": starting", ActionName(state), kRowTitle[row]);
    gLastAtaErr = noErr; gLastFileErr = noErr;
    sprintf(st, "%s %s\311", row == ROW_ATI ? "Changing" : "Reading", kRowNoun[row]);
    SetStatus(st);
    gWrittenBase = disk_sectors_written;
    gPhase = PH_CHANGE;
    switch (row) {
        case ROW_CLOCK: err = clock_apply(&gRhap, undo); break;
        case ROW_BOOTX: err = BootxApply(undo); break;
        case ROW_RAGE:  err = RageApply(undo); break;
        case ROW_MODE:  err = mode1080_apply(&gRhap, undo); break;
        case ROW_NVRAM: err = nvram_apply(&gRhap, undo); break;
        default:        err = AtiApply(undo); break;
    }
    gPhase = PH_OTHER;
    Logf("%s \"%s\": %lu sectors written", ActionName(state), kRowTitle[row],
         (unsigned long)(disk_sectors_written - gWrittenBase));
    sprintf(line, "%s: %s.", kRowTitle[row], error_name(err));
    detail[0] = 0;
    if (row == ROW_RAGE && err == E_NOBACKUP)
        strcpy(detail, "The backup file made when the driver was installed from this app is needed for undo.");
    else if (row == ROW_BOOTX && err == E_NOBACKUP)
        sprintf(detail, "Needs \"%s\" (saved when the patch was applied) or \"%s\" next to this app.",
                kBootxBackupName, kBootxPrevName);
    else if (row == ROW_BOOTX && gBootxSaveFailed)
        strcpy(detail, "Could not save a header file next to this app, so nothing was written.");
    else if (row == ROW_BOOTX && err == E_OK && gBootxUndoPrev)
        sprintf(detail, "No original header was available: the previous patched header %s (from \"%s\") was put back.",
                EarlierName(gBootxUndoPrev), kBootxPrevName);
    else if (row == ROW_BOOTX && err == E_BADSOURCE)
        strcpy(detail, "The patched header made from the disk's original failed its check; nothing was written.");
    else if (row == ROW_RAGE && err == E_BADSOURCE)
        strcpy(detail, "The \"ATI Driver Update\" extension in this System Folder is not the expected version.");
    else if (err != E_OK && gLastAtaErr != noErr)
        sprintf(detail, "The ATA Manager reported error %d.", (int)gLastAtaErr);
    else if (err != E_OK && gLastFileErr != noErr)
        sprintf(detail, "The File Manager reported error %d.", (int)gLastFileErr);
    else if (err == E_OK && row == ROW_ATI)
        strcpy(detail, "Restart Mac OS 9 for the change to take effect.");
    SetStatus("Checking the disk again\311");
    Rescan();
    SetMsg(line, detail);
}

/* ---------- background work ----------
 *
 * A scan or a confirmed row command is a job. The main thread starts it (StartJob) and
 * keeps running the event loop; the job runs in a cooperative Thread Manager thread,
 * the worker. Cooperative threads switch only where one of them yields, so there is no
 * locking: the worker yields from Progress, which core calls after every run of at most
 * 32 sectors it reads or writes, but at most once per tick (1/60 s). While the worker
 * runs, the main thread's loop calls WaitNextEvent without sleeping, redraws the status
 * line and bar (at most 10 times a second), and yields back to the worker.
 *
 * The worker does no drawing and handles no events; only the main thread touches the
 * window, controls, menus and cursor. While a job runs (gBusy), every command that could
 * start another job or quit is disabled and refused as well: a job, and in particular one
 * that has begun writing, always runs to its end. Quit is refused, not deferred. Dragging
 * the window or holding a menu open pauses the worker between two disk calls until the
 * mouse is released (the Toolbox's tracking loops do not yield); nothing is lost.
 *
 * If no thread can be made, the job runs on the main thread as in earlier versions:
 * Progress then draws the status line and bar itself, but the window is not live.
 */

#define WORKER_STACK (64L * 1024)

static Rect BarRect(void)
{
    Rect r;
    SetRect(&r, 16, MSG_V + 6, 340, MSG_V + 18);
    return r;
}

static short BarValue(void)
{
    u32 done = disk_sectors_read + disk_sectors_written - gProgBase;
    u32 v;
    if (!gProgTotal) return 0;
    v = done >= gProgTotal ? 990 : (u32)(((unsigned long long)done * 1000) / gProgTotal);
    return (short)(v > 990 ? 990 : v);     /* full only when done: the total is an estimate */
}

/* QuickDraw bar for systems without the Appearance Manager: only the part that changed
 * is painted, so it does not flicker. */
static void DrawBarQD(short v, int whole)
{
    static const RGBColor kFill = { 0x3333, 0x3333, 0x9999 };
    Rect r = BarRect(), f;
    if (whole) { PenNormal(); FrameRect(&r); }
    InsetRect(&r, 1, 1);
    f = r;
    f.right = r.left + (short)((long)(r.right - r.left) * v / 1000);
    RGBForeColor(&kFill); PaintRect(&f); ForeColor(blackColor);
    r.left = f.right;
    EraseRect(&r);
}

/* Status line, bar and note while a job runs. whole: draw everything (update, start). */
static void DrawBusy(int whole)
{
    short v = BarValue();
    TextFont(applFont); TextSize(10); TextFace(normal);
    if (whole || strcmp(gStatus, gShownStatus) != 0) {
        Rect r;
        SetRect(&r, 16, MSG_V - 11, 350, MSG_V + 4);
        EraseRect(&r);
        DrawC(16, MSG_V, gStatus);
        strcpy(gShownStatus, gStatus);
    }
    if (gBar) {
        if (v != GetControlValue(gBar)) SetControlValue(gBar, v);
    } else if (whole || v != gShownBar) {
        DrawBarQD(v, whole);
    }
    gShownBar = v;
    if (whole && gQuitRefused) DrawC(16, MSG_V + 32, "The patcher can quit when this has finished.");
}

/* Main thread: brings the status line and bar up to date, at most 10 times a second. */
static void DrawProgress(void)
{
    GrafPtr saved;
    unsigned long now = TickCount();
    if (!gBusy || now - gLastDraw < 6) return;
    gLastDraw = now;
    GetPort(&saved);
    SetPort(gWin);
    DrawBusy(0);
    SetPort(saved);
}

/* Called by core after every disk call it makes (disk_progress). */
static void Progress(void)
{
    if (gPhase == PH_LOCATE) {
        /* rhap_locate fills in gRhap as it goes: name the step it has reached */
        if (gRhap.info[2][0]) SetStatus("Looking for the Rage 128 driver file\311");
        else if (gRhap.kernel.kind == 1 && gRhap.kernel.size == KERNEL_SIZE) SetStatus("Checking the kernel (2.9 MB)\311");
    } else if (gPhase == PH_CHANGE && disk_sectors_written != gWrittenBase && gJobRow >= 0) {
        if (strncmp(gStatus, "Writing", 7) != 0) {
            char st[120];
            sprintf(st, "Writing %s\311", kRowNoun[gJobRow]);
            SetStatus(st);
        }
    }
    if (gInWorker) {
        if (TickCount() != gLastYield) {
            YieldToAnyThread();
            gLastYield = TickCount();
        }
    } else {
        DrawProgress();
    }
}

static void RunJob(void)
{
    if (gJobRow < 0) Rescan();
    else DoRow(gJobRow);
}

static voidPtr JobEntry(void *param)
{
    (void)param;
    RunJob();
    gJobDone = 1;            /* last: the thread ends without yielding again */
    return NULL;
}

/* Enables or disables everything that would start a job or quit. */
static void SetBusyUI(int busy)
{
    MenuHandle m;
    int i;
    SetPort(gWin);
    if (busy) for (i = 0; i < NROWS; i++) HiliteControl(gRowBtn[i], 255);    /* Refresh restores them */
    HiliteControl(gRescanBtn, busy ? 255 : 0);
    HiliteControl(gQuitBtn, busy ? 255 : 0);
    m = GetMenuHandle(kAppleMenu);
    if (busy) DisableItem(m, 1); else EnableItem(m, 1);
    m = GetMenuHandle(kFileMenu);
    if (busy) { DisableItem(m, 1); DisableItem(m, 3); } else { EnableItem(m, 1); EnableItem(m, 3); }
    m = GetMenuHandle(kPatchMenu);
    if (busy) DisableItem(m, 0); else EnableItem(m, 0);
    DrawMenuBar();
    if (gBar) {
        if (busy) { SetControlValue(gBar, 0); ShowControl(gBar); }
        else HideControl(gBar);
    }
}

static int InFront(void)
{
    ProcessSerialNumber front, me;
    Boolean same = false;
    if (GetFrontProcess(&front) != noErr || GetCurrentProcess(&me) != noErr) return 1;
    return SameProcess(&front, &me, &same) == noErr && same;
}

/* row: the row to change, or -1 to scan. Main thread only. */
static void StartJob(int row)
{
    ThreadID tid;
    OSErr err;
    if (gBusy) { SysBeep(10); return; }       /* cannot happen: every way here is disabled meanwhile */
    gBusy = 1; gJobDone = 0; gJobRow = row; gArmed = -1; gQuitRefused = 0;
    gProgBase = disk_sectors_read + disk_sectors_written;
    gProgTotal = (row < 0 ? 0 : kRowSectors[row]) + SCAN_SECTORS;
    gPhase = PH_OTHER;
    SetStatus(row < 0 ? "Looking for the Rhapsody disk\311" : "Starting\311");
    SetBusyUI(1);
    SetCursor(*GetCursor(watchCursor)); gWatchShown = 1;
    Refresh();
    gLastYield = gLastDraw = TickCount();
    err = NewThread(kCooperativeThread, JobEntry, NULL, WORKER_STACK, 0, NULL, &tid);
    if (err == noErr) { gInWorker = 1; return; }
    Logf("could not start a thread (error %d): working without updating the window", (int)err);
    gInWorker = 0;
    RunJob();
    gJobDone = 1;
}

/* Main thread, once gJobDone is set. */
static void FinishJob(void)
{
    gBusy = 0; gJobDone = 0; gInWorker = 0;
    SetBusyUI(0);
    if (InFront()) InitCursor();
    gWatchShown = 0;
    Refresh();
}

/* While a job runs, the watch shows over the window and the arrow elsewhere; the cursor
 * is left alone while another application is in front. */
static void TrackBusyCursor(void)
{
    GrafPtr saved;
    Point pt;
    int want;
    if (!InFront()) { gWatchShown = -1; return; }   /* set it again when back in front */
    GetPort(&saved);
    SetPort(gWin);
    GetMouse(&pt);
    SetPort(saved);
    want = gBusy && FrontWindow() == gWin && PtInRect(pt, &gWin->portRect);
    if (want != gWatchShown) {
        if (want) SetCursor(*GetCursor(watchCursor)); else InitCursor();
        gWatchShown = want;
    }
}

static void RefuseWhileBusy(const char *what)
{
    Logf("%s refused: an operation is running", what);
    SysBeep(10);
    if (strcmp(what, "quit") == 0 && !gQuitRefused) {
        gQuitRefused = 1;
        SetPort(gWin);
        TextFont(applFont); TextSize(10);
        DrawC(16, MSG_V + 32, "The patcher can quit when this has finished.");
    }
}

static void Quit(void)
{
    if (gBusy) RefuseWhileBusy("quit");
    else gDone = 1;
}

static void Scan(void)
{
    if (gBusy) { RefuseWhileBusy("rescan"); return; }
    SetMsg("", "");
    StartJob(-1);
}

/* First request arms the row (its button becomes Confirm); the second one carries it out. */
static void RowCommand(int row)
{
    char a[200];
    int st = gRowState[row];
    if (gBusy) { RefuseWhileBusy("row command"); return; }
    if (!Actionable(st)) {
        Logf("request for \"%s\" ignored: state is %s", kRowTitle[row], state_name(st));
        SysBeep(10);
        return;
    }
    if (gArmed == row) { gArmed = -1; StartJob(row); return; }
    gArmed = row;
    sprintf(a, "Click Confirm to %s: %s", st == ST_ORIGINAL ? "apply" : st == ST_PATCHED ? "undo" : "update", kRowTitle[row]);
    if (row == ROW_BOOTX && st == ST_PATCHED &&
        bootx_undo_source(LoadBootxBackup(), LoadBootxPrev()) == BOOTX_UNDO_PREVIOUS)
        SetMsg(a, bootx_earlier_version(gBootxPrev) == BOOTX_V_V3
                  ? "No original here: Undo puts back the previous patched header (v3). Click elsewhere to cancel."
                  : "No original here: Undo puts back the previous patched header (v2). Click elsewhere to cancel.");
    else
        SetMsg(a, row == ROW_ATI ? "This changes the ATI Driver Update file. Click anywhere else to cancel."
                                 : "This writes to the Rhapsody disk. Click anywhere else to cancel.");
    Refresh();
}

static void Disarm(void)
{
    if (gArmed < 0 || gBusy) return;
    gArmed = -1;
    SetMsg("Cancelled; nothing was written.", "");
    Refresh();
}

/* ---------- window ---------- */

static void DrawContents(void)
{
    int i;
    Rect r = gWin->portRect;
    EraseRect(&r);
    TextFont(systemFont); TextSize(12); TextFace(bold);
    DrawC(16, 26, gBusy && gJobRow < 0 ? "Looking for the Rhapsody disk and its system files..." : gShowDiskLine);
    TextFace(normal);
    for (i = 0; i < NROWS; i++) {
        short v = 64 + i * 44;
        TextFont(systemFont); TextSize(12);
        DrawC(16, v, kRowTitle[i]);
        TextFont(applFont); TextSize(10);
        if (gBusy && gJobRow < 0) DrawC(28, v + 15, "checking\311");
        else if (gBusy && i == gJobRow) DrawC(28, v + 15, "being changed\311");
        else if (i == ROW_ATI && !gShowAtiFound) DrawC(28, v + 15, "\"ATI Driver Update\" not found, or not the expected version");
        else if (i != ROW_ATI && !gShowHaveDisk) DrawC(28, v + 15, "no Rhapsody disk");
        else DrawC(28, v + 15, state_name(gShowState[i]));
    }
    TextFont(applFont); TextSize(10);
    if (gBusy) {
        DrawBusy(1);
    } else {
        DrawC(16, MSG_V, gMsg[0]);
        DrawC(16, MSG_V + 14, gMsg[1]);
    }
    DrawControls(gWin);
}

static void MakeWindow(void)
{
    Rect r; int i; long appr;
    SetRect(&r, 60, 44, 60 + 560, 44 + WIN_HEIGHT);
    gWin = NewCWindow(NULL, &r, "\pRhapsody MDD Patcher", true, noGrowDocProc, (WindowPtr)-1, true, 0);
    SetPort(gWin);
    for (i = 0; i < NROWS; i++) {
        SetRect(&r, 460, 50 + i * 44, 540, 70 + i * 44);
        gRowBtn[i] = NewControl(gWin, &r, "\p-", true, 0, 0, 1, pushButProc, i);
    }
    SetRect(&r, 360, WIN_HEIGHT - 36, 440, WIN_HEIGHT - 16);
    gRescanBtn = NewControl(gWin, &r, "\pRescan", true, 0, 0, 1, pushButProc, kRefRescan);
    SetRect(&r, 460, WIN_HEIGHT - 36, 540, WIN_HEIGHT - 16);
    gQuitBtn = NewControl(gWin, &r, "\pQuit", true, 0, 0, 1, pushButProc, kRefQuit);
    /* The progress bar is the Appearance Manager's (Mac OS 8 and later), hidden until a job runs. */
    gBar = NULL;
    if (Gestalt(gestaltAppearanceAttr, &appr) == noErr && (appr & (1L << gestaltAppearanceExists))) {
        r = BarRect();
        gBar = NewControl(gWin, &r, "\p", false, 0, 0, 1000, kControlProgressBarProc, kRefBar);
    }
}

static void MakeMenus(void)
{
    MenuHandle m;
    m = NewMenu(kAppleMenu, "\p\024");
    AppendMenu(m, "\pAbout Rhapsody MDD Patcher;(-");
    AppendResMenu(m, 'DRVR');
    InsertMenu(m, 0);
    m = NewMenu(kFileMenu, "\pFile");
    AppendMenu(m, "\pRescan/R;(-;Quit/Q");
    InsertMenu(m, 0);
    m = NewMenu(kPatchMenu, "\pPatches");      /* same commands as the buttons */
    {
        int i;
        for (i = 0; i < NROWS; i++) {
            Str255 p;
            AppendMenu(m, "\px");
            c2p(kRowTitle[i], p);
            SetMenuItemText(m, i + 1, p);
        }
    }
    InsertMenu(m, 0);
    DrawMenuBar();
}

static void DoMenu(long choice)
{
    short menu = HiWord(choice), item = LoWord(choice);
    if (menu == kAppleMenu) {
        if (item == 1) {
            if (gBusy) RefuseWhileBusy("about");
            else {
                gArmed = -1;
                SetMsg("Rhapsody MDD Patcher " APP_VERSION ": patches a Rhapsody 5.6 (Mac OS X Server 1.2v3) disk",
                       "so it boots on a Power Mac G4 Mirrored Drive Doors. Every change can be undone.");
                Refresh();
            }
        } else if (item > 1) { Str255 name; GetMenuItemText(GetMenuHandle(kAppleMenu), item, name); OpenDeskAcc(name); }
    } else if (menu == kFileMenu) {
        if (item == 1) Scan();
        else if (item == 3) Quit();
    } else if (menu == kPatchMenu) {
        if (item >= 1 && item <= NROWS) { Logf("menu: Patches item %d", (int)item); RowCommand(item - 1); }
    }
    HiliteMenu(0);
}

static void DoClick(EventRecord *e)
{
    WindowPtr w; ControlHandle c; Point pt;
    short part = FindWindow(e->where, &w);
    switch (part) {
        case inMenuBar: DoMenu(MenuSelect(e->where)); break;
        case inSysWindow: SystemClick(e, w); break;
        case inDrag: DragWindow(w, e->where, &qd.screenBits.bounds); break;
        case inGoAway: if (TrackGoAway(w, e->where)) Quit(); break;
        case inContent:
            if (w != FrontWindow()) { SelectWindow(w); break; }
            if (gBusy) break;                       /* every control is disabled meanwhile */
            SetPort(w); pt = e->where; GlobalToLocal(&pt);
            c = NULL;
            part = FindControl(pt, w, &c);
            if (part && c && GetControlReference(c) != kRefBar) {
                long ref = GetControlReference(c);
                short tracked = TrackControl(c, pt, NULL);
                Logf("click at %d,%d: control %ld, part %d, tracked %d", (int)pt.h, (int)pt.v, ref, (int)part, (int)tracked);
                if (!tracked) break;
                if (ref == kRefRescan) Scan();
                else if (ref == kRefQuit) Quit();
                else if (ref >= 0 && ref < NROWS) RowCommand((int)ref);
            } else {
                Logf("click at %d,%d: no control", (int)pt.h, (int)pt.v);
                Disarm();
            }
            break;
    }
}

int main(void)
{
    EventRecord e;

    MaxApplZone();
    InitGraf(&qd.thePort); InitFonts(); InitWindows(); InitMenus(); TEInit(); InitDialogs(NULL); InitCursor();
    FlushEvents(everyEvent, 0);

    MakeMenus();
    MakeWindow();
    SetMsg("", "");
    LogLine("--- Rhapsody MDD Patcher " APP_VERSION " started ---");
    LogLine(bootx_has_embedded() ? "boot loader: Apple's original header is built in"
                                 : "boot loader: no built-in original; undo uses \"BootX header backup\"");
    disk_progress = Progress;
    StartJob(-1);

    while (!gDone) {
        /* While a job runs: no sleeping, and the worker gets the time between events. */
        if (WaitNextEvent(everyEvent, &e, gBusy ? 0 : 30, NULL)) {
            switch (e.what) {
                case mouseDown: DoClick(&e); break;
                case keyDown: case autoKey:
                    if (e.modifiers & cmdKey) DoMenu(MenuKey((char)(e.message & charCodeMask)));
                    break;
                case updateEvt:
                    if ((WindowPtr)e.message == gWin) { SetPort(gWin); BeginUpdate(gWin); DrawContents(); EndUpdate(gWin); }
                    else { BeginUpdate((WindowPtr)e.message); EndUpdate((WindowPtr)e.message); }
                    break;
            }
        }
        if (gBusy) {
            if (gJobDone) FinishJob();
            else {
                DrawProgress();
                TrackBusyCursor();
                YieldToAnyThread();
            }
        }
    }
    return 0;
}
