// websrv homebrew entry for PCC (Player Cloud Connect).
// Must be named main(); websrv calls it to render the tile. main() must return
// within 5s (onclick handlers have no such limit). All returned fields optional.
//
// We keep the launchable ELF named "pcc.elf" (not the default "eboot.elf") and
// point websrv at it explicitly here. window.workingDir is injected by websrv:
// the folder holding this file (e.g. /data/homebrew/PCC), so this works wherever
// the folder is installed. imgPath is omitted so sce_sys/icon0.png is used.
async function main() {
    return {
        mainText: "PCC",
        secondaryText: "Player Cloud Connect",
        onclick: async () => {
            // websrv's /hbldr reads this path straight off disk, so pass the
            // bare filesystem path WITHOUT the /fs URL-route prefix. workingDir
            // is the folder holding this file (e.g. /data/homebrew/PCC); strip a
            // leading /fs if websrv ever injects it.
            let dir = window.workingDir || "/data/homebrew/PCC";
            if (dir.indexOf("/fs/") === 0) dir = dir.slice(3);
            await ApiClient.launchApp(dir + "/pcc.elf");
            return true; // launched -> websrv shows the "you can exit now" text
        }
    };
}
