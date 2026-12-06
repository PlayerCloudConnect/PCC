#!/usr/bin/env python3
"""param.json for PCC as a native app.

    mkparam-native.py <TITLEID> <VERSION> <out>

The twenty-key shape, which is not invented: it was read off PPSA99350 on the
console, and the file under PCC's own working tile is the same shape. The SDK
sample's three-key version is for a freestanding eboot with no modules.

applicationDrmType "free" matters - without it the tile shows a padlock,
because the system looks for a licence and does not find one.
"""
import io
import json
import sys

TITLE_NAME = "PCC - Player Cloud Connect"


def param(title_id, version):
    major, minor, patch = (int(x) for x in (version.split(".") + ["0", "0"])[:3])
    return {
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
            "en-US": {"titleName": TITLE_NAME},
        },
        "masterVersion": "%02d.%02d" % (major, minor),
        "requiredSystemSoftwareVersion": "0x0000000000000000",
        "sdkVersion": "0x0000000000000000",
        "titleId": title_id,
        "versionFileUri": "",
    }


def main(argv):
    if len(argv) != 4:
        print(__doc__)
        return 2
    title_id, version, out = argv[1], argv[2], argv[3]
    io.open(out, "w", encoding="utf-8", newline="\n").write(
        json.dumps(param(title_id, version), indent=2, sort_keys=True) + "\n")
    print("%s -> %s version %s" % (out, title_id, version))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
