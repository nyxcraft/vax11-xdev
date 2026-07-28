"""Run each command binary and count the ones that hit an unimplemented syscall.

apsim gives the guest the REAL filesystem, so a sweep that runs a few hundred
vintage binaries needs a blocklist -- `rm', `dd', `newfs' and friends would do
exactly what they are told.  Everything runs with stdin from /dev/null, a short
timeout, and cwd in a throwaway directory."""
import os, re, subprocess, sys, collections

TREE, KERN = os.path.abspath(sys.argv[1]), sys.argv[2]
REL = sys.argv[3] if len(sys.argv) > 3 else "3.0"
DIRS = set(sys.argv[4].split(",")) if len(sys.argv) > 4 else None
APSIM = "/home/su-nkisseberth/vax11-unix-xdev/bin/vax11-apsim"
SAND = "/home/su-nkisseberth/.cache/claude-vax11-apsim/sandbox"

DANGER = set("""rm rmdir mv cp dd ln mkdir chmod chown chgrp touch newfs mkfs fsck
 dump restore rdump rrestore halt reboot shutdown init mknod clri fsdb sync umount
 mount swapon fastboot fasthalt savecore edquota quotaon quotaoff repquota tunefs
 dcheck icheck ncheck kill killall renice passwd vipw chpass adduser userdel
 crash setld update sa accton ac dumpfs chpt iostat pac lpc lpd sendmail uucico
 uuxqt cron atrun getty login su rlogin rsh rcp ftp tftp telnet write wall mesg
 talk mail binmail Mail msgs news vi ex ed sed awk csh sh ksh more less pg man
 nroff troff tbl eqn pic refer spell lookbib indxbib""".split())

# Where the commands live.  The base releases keep them in four places; the
# Unsupported tapes scatter them through usr/new, usr/games and friends, so the
# list is overridable -- a binary the sweep never looks at is not evidence of
# anything.
DEFAULT_DIRS = ("bin", "usr/bin", "usr/ucb", "etc")

cmds, unreadable = [], []
for d in (sorted(DIRS) if DIRS else DEFAULT_DIRS):
    p = os.path.join(TREE, d)
    if not os.path.isdir(p):
        continue
    for f in sorted(os.listdir(p)):
        fp = os.path.join(p, f)
        if not os.path.isfile(fp) or f in DANGER:
            continue
        try:
            with open(fp, "rb") as fh:
                m = fh.read(2)
        except OSError:
            unreadable.append(f)          # execute-only on the original system
            continue
        if m != b"\x08\x01" and m != b"\x0b\x01" and m != b"\x07\x01":
            continue                      # 0410 / 0413 / 0407 little-endian
        cmds.append(fp)

os.makedirs(SAND, exist_ok=True)
# APSIM_ROOT prefixes the guest's absolute paths, so /etc/passwd resolves inside
# the extracted tree rather than the host's -- the sweep runs a few hundred
# vintage binaries and they should not be able to reach out of it.
env = dict(os.environ, VAX11_UNIVERSE=KERN, APSIM_ULTRIX=REL,
           APSIM_DOMAIN="apsim.test", APSIM_ROOT=TREE)
miss = collections.Counter()
bad, ok = [], 0
for i, c in enumerate(cmds):
    print("  [%3d/%3d] %s" % (i + 1, len(cmds), os.path.basename(c)),
          file=sys.stderr, flush=True)
    try:
        # start_new_session: some /etc binaries signal their process GROUP on
        # the way out, and without this the sweep kills itself partway through.
        r = subprocess.run([APSIM, os.path.abspath(c)], capture_output=True,
                           timeout=3, env=env, cwd=SAND,
                           stdin=subprocess.DEVNULL, start_new_session=True)
        out = (r.stdout + r.stderr).decode("latin-1")
    except subprocess.TimeoutExpired:
        ok += 1                            # waiting for input is not a miss
        continue
    hits = re.findall(r"syscall (\d+) unimplemented", out)
    if hits:
        bad.append((os.path.basename(c), sorted(set(hits))))
        miss.update(set(hits))   # count BINARIES, not repeated messages
    else:
        ok += 1

print("%d of %d command binaries ran without an unimplemented syscall" % (ok, len(cmds)))
if unreadable:
    # Do not let these vanish from the denominator: mode 0111 was a real
    # choice on these systems (the uucp set), and a file skipped for being
    # unreadable is untested, not passing.
    print("NOT TESTED -- unreadable as extracted (%d): %s"
          % (len(unreadable), ", ".join(sorted(unreadable))))
if miss:
    print("missing calls, by how many binaries want them:")
    for n, k in miss.most_common():
        print("   syscall %-4s %d" % (n, k))
    for n in sorted(miss):
        who = [b[0] for b in bad if n in b[1]]
        print("   %-5s wanted by: %s" % (n, ", ".join(sorted(who))))
