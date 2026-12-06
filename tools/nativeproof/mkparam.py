#!/usr/bin/env python3
"""param.json for the native probe title.

    mkparam.py <TITLEID> <out>

The shape is the one PCC already measured off PPSA99350 on this console, with
one addition that is the whole point of the probe:

    kernel.flexibleMemorySize

That is the title's own memory budget, in bytes, and the kernel takes it from
here. It is what a native app has and an elfldr payload does not - the reason
PCC needs websrv to hijack SceSysCore and borrow its display memory. 1 GiB is the top of
the range the kernel accepts (2 MiB to 1 GiB).

It was 256 MiB first, which is four times what SDL's ps5 driver asks for and
looked generous. It was not the binding limit - the probe got SDL's video
driver up and then failed an 8 MiB malloc - so this is set to the ceiling to
take the question off the table while the heap is measured.
"""
import io
import json
import sys

FLEXIBLE_MEMORY = 1024 * 1024 * 1024


def param(title_id):
    return {
        "ageLevel": {"default": 0},
        "applicationCategoryType": 0,
        # Without this the tile shows a padlock: no applicationDrmType means
        # the system looks for a licence and finds none.
        "applicationDrmType": "free",
        "attribute": 0,
        "attribute2": 0,
        "attribute3": 524352,
        "conceptId": title_id[4:],
        "contentBadgeType": 1,
        "contentId": "UP9000-%s_00-PCCNATIVEPROBE01" % title_id,
        "contentVersion": "01.000.000",
        "downloadDataSize": 256,
        "gameIntent": {"permittedIntents": [{"intentType": "launchActivity"}]},
        "kernel": {"flexibleMemorySize": FLEXIBLE_MEMORY},
        "localizedParameters": {
            "defaultLanguage": "en-US",
            "en-US": {"titleName": "PCC Native Probe"},
        },
        "masterVersion": "01.00",
        "requiredSystemSoftwareVersion": "0x0000000000000000",
        "sdkVersion": "0x0000000000000000",
        "titleId": title_id,
        "versionFileUri": "",
    }


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 2
    title_id, out = argv[1], argv[2]
    p = param(title_id)
    io.open(out, "w", encoding="utf-8", newline=chr(10)).write(
        json.dumps(p, indent=2, sort_keys=True) + chr(10))
    print("%s -> %s category %d, flexibleMemorySize %d MiB"
          % (out, title_id, p["applicationCategoryType"],
             FLEXIBLE_MEMORY // 1048576))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
