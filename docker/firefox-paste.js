
// Firefox restricts background clipboard reads. Give its native paste command
// a temporary editable target only while the user is pasting into the desktop.
if (/Firefox\//i.test(navigator.userAgent)) {
    window.addEventListener("keydown", event => {
        const rfb = o.rfb;
        const screen = document.activeElement;
        if (!event.isTrusted || !event.ctrlKey || event.altKey || event.shiftKey ||
            event.code !== "KeyV" || screen?.tagName !== "CANVAS" || !rfb?.clipboardUp ||
            rfb.viewOnly || !o.getSetting("clipboard_seamless")) return;
        event.stopImmediatePropagation();
        const field = document.createElement("textarea");
        field.style.cssText = "position:fixed;left:0;top:0;opacity:0;pointer-events:none";
        document.body.append(field);
        const finish = () => {
            if (document.activeElement === field) screen.focus({preventScroll:true});
            field.remove();
        };
        field.addEventListener("paste", paste => {
            paste.preventDefault();
            paste.stopImmediatePropagation();
            const text = paste.clipboardData?.getData("text/plain");
            finish();
            if (!paste.isTrusted || !text || o.rfb !== rfb) return;
            rfb.clipboardPasteFrom(text);
            rfb.sendKey(0xffe3, "ControlLeft", true);
            rfb.sendKey(0x76, "KeyV");
            rfb.sendKey(0xffe3, "ControlLeft", false);
        }, {once:true});
        field.focus({preventScroll:true});
        setTimeout(finish, 1000);
    }, true);
}
