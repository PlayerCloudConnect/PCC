#!/usr/bin/env python3
"""Write the native app's sce_sys/param.json.

This is NOT the same file as PCC's own sce_sys/param.json. That one describes
the websrv payload and only websrv ever reads it. This one describes a native
application to the PS5 itself, and the system is fussy about it: a tile whose
param.json is missing fields it wants is a tile that will not launch.

So rather than invent the shape, it is copied field for field from an app on
the console that demonstrably works - PPSA99350, Steam Remote Play, read back
out of /user/app over websrv's filesystem view. The fields that are not
obviously optional and that PCC's payload param.json lacked entirely:

    applicationDrmType  "free"
    attribute3          524352
    conceptId           the digits of the title id
    contentBadgeType    1
    downloadDataSize    256
    gameIntent          one permitted intent, launchActivity
    ageLevel            default 0
    sdkVersion          "0x0000000000000000"
    versionFileUri      ""

and requiredSystemSoftwareVersion, which in a native param.json is a hex word
("0x0000000000000000"), not the dotted "05.500.000" the payload file carries.

Version comes from PCC_VERSION in src/main.c, the one place it is written.
"""
import io
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def version():
    src = io.open(os.path.join(ROOT, "src", "main.c"), encoding="utf-8").read()
    m = re.search(r'#define PCC_VERSION "([0-9.]+)"', src)
    if not m:
        sys.exit("ERROR: could not find PCC_VERSION in src/main.c")
    return m.group(1)


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 2
    title_id, out = argv[1], argv[2]

    ver = version()
    major, minor, patch = (int(x) for x in (ver.split(".") + ["0", "0"])[:3])

    p = {
        "ageLevel": {"default": 0},
        "applicationCategoryType": 0,
        "applicationDrmType": "free",
        "attribute": 0,
        "attribute2": 0,
        "attribute3": 524352,
        "conceptId": title_id[4:],
        "contentBadgeType": 1,
        "contentId": "UP9000-%s_00-PLAYERCLOUDCONN0" % title_id,
        "contentVersion": "%02d.%03d.%03d" % (major, minor, patch),
        "downloadDataSize": 256,
        "gameIntent": {"permittedIntents": [{"intentType": "launchActivity"}]},
        "localizedParameters": {
            "defaultLanguage": "en-US",
            "en-US": {"titleName": "PCC - Player Cloud Connect"},
        },
        "masterVersion": "%02d.%02d" % (major, minor),
        "requiredSystemSoftwareVersion": "0x0000000000000000",
        "sdkVersion": "0x0000000000000000",
        "titleId": title_id,
        "versionFileUri": "",
    }

    os.makedirs(os.path.dirname(out), exist_ok=True)
    io.open(out, "w", encoding="utf-8", newline="\n").write(
        json.dumps(p, indent=2, sort_keys=True) + "\n")
    print("%s -> %s %s" % (out, title_id, p["contentVersion"]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
