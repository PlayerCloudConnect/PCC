#!/usr/bin/env python3
"""Write a native app's sce_sys/param.json - user copy or system copy.

    mkparam.py <TITLEID> <out>            the /user/app copy
    mkparam.py --system <TITLEID> <out>   the /system_ex/app copy

WHY THIS IS SO SHORT
--------------------
The first attempt at this modelled the file on PPSA99350 (Steam Remote Play),
read off the console: twenty keys including gameIntent, contentBadgeType,
applicationDrmType and a downloadDataSize. The tile launched and the system
killed it before main() ran - no trace file was written anywhere, so the
binary never executed at all.

PPSA99350 is a full native app built with a native toolchain, 1.4 MB with its
own sce_module/libc.prx. Its param.json describes that. A freestanding eboot
with no modules is a different animal, and the SDK ships the param.json that
belongs to it, in samples/install_app: three keys, nothing else. So that is
what this writes. Every field not present here is one that was guessed, and
guessing is what went wrong the first time.

The two copies differ in exactly one value, applicationCategoryType:

    /user/app/<ID>/sce_sys/param.json           0
    /system_ex/app/<ID>/sce_sys/param.json      33554432  (0x2000000)

and the system copy has to be written AFTER sceAppInstUtilAppInstallTitleDir
has run, which is the order the sample's own install target uses.
"""
import io
import json
import os
import sys

CATEGORY_USER = 0
CATEGORY_SYSTEM = 33554432

TITLE_NAME = "PCC - Player Cloud Connect"


def main(argv):
    args = list(argv[1:])
    system = False
    if args and args[0] == "--system":
        system = True
        args.pop(0)
    if len(args) != 2:
        print(__doc__)
        return 2
    title_id, out = args

    p = {
        "applicationCategoryType": CATEGORY_SYSTEM if system else CATEGORY_USER,
        "localizedParameters": {
            "defaultLanguage": "en-US",
            "en-US": {"titleName": TITLE_NAME},
        },
        "titleId": title_id,
    }

    d = os.path.dirname(out)
    if d:
        os.makedirs(d, exist_ok=True)
    io.open(out, "w", encoding="utf-8", newline="\n").write(
        json.dumps(p, indent=4) + "\n")
    print("%s -> %s category %d" % (out, title_id, p["applicationCategoryType"]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
