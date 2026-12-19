/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Pre-launchd disabled.plist policy for TB375FC iPadOS 27.0.1 (24A446).
 *
 * Called from bsd/kern/kern_exec.c load_init_program() right before /sbin/launchd
 * execs, after /private/var (32 GiB persistent APFS Data) is mounted.
 * Silences daemons without hardware (watchdogd, fairplayd.A2, bluetoothd, aonsensed,
 * cameracaptured, CommCenter, gamed, etc.) so they do not crash-loop or trigger
 * periodic stackshots during boot.
 */
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/proc.h>
#include <sys/stat.h>
#include <sys/sysproto.h>
#include <sys/systm.h>
#include <stdint.h>
#include <string.h>

static int
tb_mkdir_mode(proc_t p, user_addr_t scratch, const char *path, int mode)
{
    int32_t res = 0;
    int err = copyout(path, scratch, strlen(path) + 1);
    if (err) return err;
    struct mkdir_args mk = {.path = scratch, .mode = mode};
    err = mkdir(p, &mk, &res);
    if (err && err != EEXIST) return err;
    struct chmod_args cm = {.path = scratch, .mode = mode};
    (void)chmod(p, &cm, &res);
    return 0;
}

static int
tb_mkdir_p(proc_t p, user_addr_t scratch, const char *path)
{
    return tb_mkdir_mode(p, scratch, path, 0755);
}

static int
tb_write_root_file(proc_t p, user_addr_t scratch, const char *path,
                   const char *data, size_t len, int mode, int unlink_first)
{
    int32_t res = 0;
    int err = copyout(path, scratch, strlen(path) + 1);
    if (err) return err;
    if (unlink_first) {
        struct unlink_args rm = {.path = scratch};
        int uerr = unlink(p, &rm, &res);
        if (uerr && uerr != ENOENT) return uerr;
    }
    struct open_args op = {
        .path = scratch,
        .flags = O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW,
        .mode = mode,
    };
    err = open(p, &op, &res);
    if (err) return err;
    int fd = res;
    for (size_t sent = 0; sent < len; ) {
        size_t piece = (len - sent < 0x1f0u) ? (len - sent) : 0x1f0u;
        err = copyout(data + sent, scratch + 0x200, piece);
        if (err) break;
        struct write_args wr = {.fd = fd, .cbuf = scratch + 0x200, .nbyte = piece};
        user_ssize_t written = 0;
        err = write(p, &wr, &written);
        if (err) break;
        if (written != (user_ssize_t)piece) {
            err = EIO;
            break;
        }
        sent += piece;
    }
    if (!err) {
        struct fchown_args ow = {.fd = fd, .uid = 0, .gid = 0};
        err = fchown(p, &ow, &res);
    }
    if (!err) {
        struct fchmod_args cm = {.fd = fd, .mode = mode};
        err = fchmod(p, &cm, &res);
    }
    if (!err) {
        struct fsync_args sy = {.fd = fd};
        err = fsync(p, &sy, &res);
    }
    struct close_args cl = {.fd = fd};
    int cerr = sys_close(p, &cl, &res);
    return err ? err : cerr;
}

int sheng_boot_watchdog_policy(void *process, uint64_t scratch_u64);

int
sheng_boot_watchdog_policy(void *process, uint64_t scratch_u64)
{
    proc_t p = (proc_t)process;
    user_addr_t scratch = (user_addr_t)scratch_u64;
    if (!p || !scratch) return 0;

    static const char kDisabledPlist[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\"><dict>\n"
        "<key>com.apple.CommCenter</key><true/>\n"
        "<key>com.apple.PerfPowerServices</key><true/>\n"
        "<key>com.apple.PerfPowerServicesExtended</key><true/>\n"
        "<key>com.apple.accessoryupdaterd</key><true/>\n"
        "<key>com.apple.adid</key><true/>\n"
        "<key>com.apple.amsengagementd</key><true/>\n"
        "<key>com.apple.aonsensed</key><true/>\n"
        "<key>com.apple.biomesyncd</key><true/>\n"
        "<key>com.apple.bluetoothd</key><true/>\n"
        "<key>com.apple.cameracaptured</key><true/>\n"
        "<key>com.apple.coreduetd</key><true/>\n"
        "<key>com.apple.dasd</key><true/>\n"
        "<key>com.apple.duetexpertd</key><true/>\n"
        "<key>com.apple.email.maild</key><true/>\n"
        "<key>com.apple.eyereliefd</key><true/>\n"
        "<key>com.apple.fairplayd.A2</key><true/>\n"
        "<key>com.apple.familycircled</key><true/>\n"
        "<key>com.apple.financed</key><true/>\n"
        "<key>com.apple.findmy.findmybeaconingd</key><true/>\n"
        "<key>com.apple.gamed</key><true/>\n"
        "<key>com.apple.icloud.searchpartyd</key><true/>\n"
        "<key>com.apple.identityservicesd</key><true/>\n"
        "<key>com.apple.locationd</key><true/>\n"
        "<key>com.apple.mediaanalysisd</key><true/>\n"
        "<key>com.apple.mediastream.mstreamd</key><true/>\n"
        "<key>com.apple.mobile.obliteration</key><true/>\n"
        "<key>com.apple.modelcatalogd</key><true/>\n"
        "<key>com.apple.ndoagent</key><true/>\n"
        "<key>com.apple.passd</key><true/>\n"
        "<key>com.apple.perfpowermetricd</key><true/>\n"
        "<key>com.apple.pfd</key><true/>\n"
        "<key>com.apple.photoanalysisd</key><true/>\n"
        "<key>com.apple.siriactionsd</key><true/>\n"
        "<key>com.apple.siriinferenced</key><true/>\n"
        "<key>com.apple.siriknowledged</key><true/>\n"
        "<key>com.apple.softwareupdateservicesd</key><true/>\n"
        "<key>com.apple.DocumentManager.DockFolderViewService</key><true/>\n"
        "<key>com.apple.filesystems.fskitd</key><true/>\n"
        "<key>com.apple.peakpowermanagerd</key><true/>\n"
        "<key>com.apple.prngseedd</key><true/>\n"
        "<key>com.apple.watchdogd</key><true/>\n"
        "</dict></plist>\n";

    (void)tb_mkdir_p(p, scratch, "/private/var/db");
    (void)tb_mkdir_p(p, scratch, "/private/var/db/com.apple.xpc.launchd");
    (void)tb_mkdir_mode(p, scratch, "/private/var/mobile/Documents", 0755);
    (void)tb_mkdir_mode(p, scratch, "/private/var/tmp", 01777);
    (void)tb_mkdir_mode(p, scratch, "/private/var/tmp/NativeAdrenoMetal.cache", 0777);
    (void)tb_mkdir_mode(p, scratch, "/private/var/tmp/NativeAdrenoMetal.cache/air-v3", 0777);
    int e1 = tb_write_root_file(p, scratch,
        "/private/var/db/com.apple.xpc.launchd/disabled.plist",
        kDisabledPlist, sizeof(kDisabledPlist) - 1, 0644, 1);
    int e2 = tb_write_root_file(p, scratch,
        "/private/var/db/com.apple.xpc.launchd/disabled.migrated",
        "", 0, 0644, 0);
    printf("TB375FC watchdog-policy: disabled.plist=%d (%zu B) migrated=%d\n",
           e1, sizeof(kDisabledPlist) - 1, e2);
    return e1 ? e1 : e2;
}
