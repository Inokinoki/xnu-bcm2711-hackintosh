#!/usr/bin/env python3
"""Lay out Apple's macOS 13.5 as a root for this kernel, from what extract.py wrote:

  tools/apfs/stage.py SYSTEM SYSTEM.json CRYPTEX CRYPTEX.json STAGE META.json

STAGE gets hard links, so it must be on the same file system. Then:
  tools/mkhfsroot.py STAGE mac.img --size 32G --journal --meta META.json

Apple's files are not changed. What differs from an installed Mac:
- the data volume's contents (Templates/Data) are in the root, there is one volume;
- the shared cache is in /System/Library/dyld: without APFS launchd cannot mount the cryptex, and dyld looks there next;
- left out: names that are not ASCII (mkhfsroot.py), and the programs and libraries in OMIT;
- only the services in CORE are enabled (launchd's own override file); /etc/rc.server is ours.
"""
import json, os, plistlib, shutil, sys

OMIT = {
    'usr/libexec/endpointsecurityd',    # boot task, launchd panics when it fails; needs Apple's EndpointSecurity kext
    'usr/libexec/rootless-init',        # labels every file for SIP, which nothing enforces here; takes very long
    # also in the shared cache; dyld prefers the files and then rejects them (patch 0059 may make this unnecessary)
    'usr/lib/system/libsystem_kernel.dylib', 'usr/lib/system/libsystem_platform.dylib',
    'usr/lib/system/libsystem_pthread.dylib',
}
CORE = set('''com.apple.logd com.apple.syslogd com.apple.notifyd com.apple.configd com.apple.distnoted.xpc.daemon
com.apple.diskarbitrationd com.apple.opendirectoryd com.apple.cfprefsd.xpc.daemon com.apple.securityd com.apple.trustd
com.apple.fseventsd com.apple.bsd.dirhelper com.apple.UserEventAgent-System com.apple.coreservices.launchservicesd
com.apple.coreservicesd com.apple.powerd com.vix.cron com.apple.getty com.apple.KernelEventAgent
com.apple.mDNSResponder.reloaded'''.split())
CRYPTEX = 'System/Volumes/Preboot/Cryptexes/OS'
CACHE = 'System/Library/dyld'

if len(sys.argv) != 7:
    sys.exit(__doc__)
system, system_json, cryptex, cryptex_json, stage, out = sys.argv[1:]
meta, skipped = {}, 0


def merge(src, src_meta, strip='', to=''):
    global skipped
    base = os.path.join(src, strip)
    for d, dirs, files in os.walk(base):
        rel = os.path.normpath(os.path.join(to, os.path.relpath(d, base)))
        os.makedirs(os.path.join(stage, rel), exist_ok=True)
        for name in list(dirs) + files:
            path, target = os.path.join(d, name), os.path.normpath(os.path.join(rel, name))
            if not name.isascii():
                skipped += 1
                if name in dirs:
                    dirs.remove(name)
                continue
            if target in OMIT or target.removeprefix(CRYPTEX + '/') in OMIT:
                continue
            dest = os.path.join(stage, target)
            if os.path.islink(dest) or os.path.isfile(dest):
                os.unlink(dest)
            if os.path.isdir(path) and not os.path.islink(path):
                os.makedirs(dest, exist_ok=True)
            else:
                os.link(path, dest, follow_symlinks=False)
            key = os.path.relpath(path, src)
            if key in src_meta:
                meta[target] = src_meta[key]


sm = json.load(open(system_json))
merge(system, sm)
merge(system, sm, 'System/Library/Templates/Data')
merge(cryptex, json.load(open(cryptex_json)), '', CRYPTEX)
os.rename(f'{stage}/{CRYPTEX}/{CACHE}', f'{stage}/{CACHE}')
os.symlink('/' + CACHE, f'{stage}/{CRYPTEX}/{CACHE}')

jobs = plistlib.load(open(f'{stage}/System/Library/xpc/launchd.plist', 'rb'))['LaunchDaemons']
labels = sorted(j['Label'] for p, j in jobs.items() if '/LaunchDaemons/' in p and 'Label' in j)
db = f'{stage}/private/var/db/com.apple.xpc.launchd'
os.makedirs(db, exist_ok=True)
with open(f'{db}/disabled.plist', 'wb') as f:
    plistlib.dump({l: l not in CORE for l in labels}, f)
shutil.copy(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'rc.server'), f'{stage}/private/etc/rc.server')
os.chmod(f'{stage}/private/etc/rc.server', 0o755)
json.dump(meta, open(out, 'w'))
print(f'{len(meta)} entries, {skipped} skipped (names not ASCII), {len(labels)} services')
