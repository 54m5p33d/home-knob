//go:build windows

// Knob Helper for Windows: a tray app that feeds the desk knob over its USB serial port.
// Sends CPU / memory / battery / network, the app in front (for the App dial), the next Outlook meeting and the time;
// opens the knob's settings page, already unlocked, in the default browser.
// Installs itself per user (no administrator rights): %LOCALAPPDATA%\Programs\Knob Helper, started at sign-in.
package main

import (
	_ "embed"
	"encoding/binary"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"time"
	"unsafe"

	"golang.org/x/sys/windows"
	"golang.org/x/sys/windows/registry"
)

//go:embed knob.ico
var iconData []byte

var (
	user32   = windows.NewLazySystemDLL("user32.dll")
	shell32  = windows.NewLazySystemDLL("shell32.dll")
	kernel32 = windows.NewLazySystemDLL("kernel32.dll")
	iphlpapi = windows.NewLazySystemDLL("iphlpapi.dll")

	pRegisterClassEx        = user32.NewProc("RegisterClassExW")
	pCreateWindowEx         = user32.NewProc("CreateWindowExW")
	pDefWindowProc          = user32.NewProc("DefWindowProcW")
	pGetMessage             = user32.NewProc("GetMessageW")
	pTranslateMessage       = user32.NewProc("TranslateMessage")
	pDispatchMessage        = user32.NewProc("DispatchMessageW")
	pPostQuitMessage        = user32.NewProc("PostQuitMessage")
	pCreatePopupMenu        = user32.NewProc("CreatePopupMenu")
	pAppendMenu             = user32.NewProc("AppendMenuW")
	pTrackPopupMenu         = user32.NewProc("TrackPopupMenu")
	pDestroyMenu            = user32.NewProc("DestroyMenu")
	pGetCursorPos           = user32.NewProc("GetCursorPos")
	pSetForegroundWindow    = user32.NewProc("SetForegroundWindow")
	pGetForegroundWindow    = user32.NewProc("GetForegroundWindow")
	pGetWindowThreadProcess = user32.NewProc("GetWindowThreadProcessId")
	pMessageBox             = user32.NewProc("MessageBoxW")
	pCreateIconFromRes      = user32.NewProc("CreateIconFromResourceEx")
	pGetSystemMetrics       = user32.NewProc("GetSystemMetrics")
	pRegisterWindowMessage  = user32.NewProc("RegisterWindowMessageW")
	pShellNotifyIcon        = shell32.NewProc("Shell_NotifyIconW")
	pShellExecute           = shell32.NewProc("ShellExecuteW")
	pGetSystemTimes         = kernel32.NewProc("GetSystemTimes")
	pGlobalMemoryStatusEx   = kernel32.NewProc("GlobalMemoryStatusEx")
	pGetSystemPowerStatus   = kernel32.NewProc("GetSystemPowerStatus")
	pQueryFullProcessName   = kernel32.NewProc("QueryFullProcessImageNameW")
	pGetIfTable             = iphlpapi.NewProc("GetIfTable")
)

const (
	appName  = "Knob Helper"
	wmTray   = 0x8001 // WM_APP + 1
	idStatus = 1
	idOpen   = 2
	idLogin  = 3
	idQuit   = 4
)

// ---- small Win32 helpers
func u16(s string) *uint16 { p, _ := windows.UTF16PtrFromString(s); return p }
func msgBox(text string, flags uintptr) int {
	r, _, _ := pMessageBox.Call(0, uintptr(unsafe.Pointer(u16(text))), uintptr(unsafe.Pointer(u16(appName))), flags)
	return int(r)
}
func shellOpen(target string) {
	pShellExecute.Call(0, uintptr(unsafe.Pointer(u16("open"))), uintptr(unsafe.Pointer(u16(target))), 0, 0, 1)
}

// ---- per-user install and start at sign-in (no administrator rights needed)
func installDir() string { return filepath.Join(os.Getenv("LOCALAPPDATA"), "Programs", appName) }
func installedExe() string { return filepath.Join(installDir(), "KnobHelper.exe") }
const runKey = `Software\Microsoft\Windows\CurrentVersion\Run`

func startsAtLogin() bool {
	k, err := registry.OpenKey(registry.CURRENT_USER, runKey, registry.QUERY_VALUE)
	if err != nil { return false }
	defer k.Close()
	_, _, err = k.GetStringValue(appName)
	return err == nil
}
func setStartAtLogin(on bool) {
	k, err := registry.OpenKey(registry.CURRENT_USER, runKey, registry.SET_VALUE)
	if err != nil { return }
	defer k.Close()
	if on { k.SetStringValue(appName, `"`+installedExe()+`"`) } else { k.DeleteValue(appName) }
}
// Running from Downloads or a USB stick: offer to install for this user, then start the installed copy.
func offerInstall() bool {
	self, _ := os.Executable()
	if strings.EqualFold(filepath.Clean(self), filepath.Clean(installedExe())) { return false }
	if msgBox("Install Knob Helper for your user account?\n\nIt goes into your own Programs folder and starts when you sign in. No administrator rights are needed.", 0x4|0x40) != 6 { return false } // MB_YESNO | MB_ICONINFORMATION, IDYES
	data, err := os.ReadFile(self)
	if err == nil { err = os.MkdirAll(installDir(), 0o755) }
	if err == nil { err = os.WriteFile(installedExe(), data, 0o755) }
	if err != nil { msgBox("Could not install: "+err.Error(), 0x10); return false }
	setStartAtLogin(true)
	shellOpen(installedExe())
	return true
}

// ---- the knob's serial port: USB 303A:4005, found in the registry (readable without administrator rights)
func findPort() string {
	active := map[string]bool{}
	if k, err := registry.OpenKey(registry.LOCAL_MACHINE, `HARDWARE\DEVICEMAP\SERIALCOMM`, registry.QUERY_VALUE); err == nil {
		names, _ := k.ReadValueNames(-1)
		for _, n := range names { if v, _, err := k.GetStringValue(n); err == nil { active[strings.ToUpper(v)] = true } }
		k.Close()
	}
	base := `SYSTEM\CurrentControlSet\Enum\USB\VID_303A&PID_4005&MI_00`
	k, err := registry.OpenKey(registry.LOCAL_MACHINE, base, registry.ENUMERATE_SUB_KEYS)
	if err != nil { return "" }
	defer k.Close()
	subs, _ := k.ReadSubKeyNames(-1)
	for _, s := range subs {
		p, err := registry.OpenKey(registry.LOCAL_MACHINE, base+`\`+s+`\Device Parameters`, registry.QUERY_VALUE)
		if err != nil { continue }
		name, _, err := p.GetStringValue("PortName"); p.Close()
		if err == nil && active[strings.ToUpper(name)] { return name }
	}
	return ""
}

type port struct {
	mu sync.Mutex
	h  windows.Handle
}
func (p *port) open(name string) bool {
	h, err := windows.CreateFile(u16(`\\.\`+name), windows.GENERIC_READ|windows.GENERIC_WRITE, 0, nil, windows.OPEN_EXISTING, 0, 0)
	if err != nil { return false }
	var dcb windows.DCB
	dcb.DCBlength = uint32(unsafe.Sizeof(dcb))
	windows.GetCommState(h, &dcb)
	dcb.BaudRate = 115200; dcb.ByteSize = 8; dcb.Flags = 0x1 | 0x10 // fBinary, DTR on
	windows.SetCommState(h, &dcb)
	to := windows.CommTimeouts{ReadIntervalTimeout: 0xFFFFFFFF, ReadTotalTimeoutConstant: 200, WriteTotalTimeoutConstant: 500}
	windows.SetCommTimeouts(h, &to)
	windows.EscapeCommFunction(h, windows.SETDTR)
	p.mu.Lock(); p.h = h; p.mu.Unlock()
	return true
}
func (p *port) isOpen() bool { p.mu.Lock(); defer p.mu.Unlock(); return p.h != 0 }
func (p *port) close() { p.mu.Lock(); if p.h != 0 { windows.CloseHandle(p.h); p.h = 0 }; p.mu.Unlock() }
func (p *port) send(line string) {
	p.mu.Lock(); h := p.h; p.mu.Unlock()
	if h == 0 { return }
	var n uint32
	if windows.WriteFile(h, []byte(strings.ReplaceAll(line, "\n", " ")+"\n"), &n, nil) != nil { p.close() }
}

// ---- stats
type filetime struct{ lo, hi uint32 }
func (f filetime) v() uint64 { return uint64(f.hi)<<32 | uint64(f.lo) }
var lastIdle, lastTotal uint64
func cpu() int {
	var idle, kern, usr filetime
	if r, _, _ := pGetSystemTimes.Call(uintptr(unsafe.Pointer(&idle)), uintptr(unsafe.Pointer(&kern)), uintptr(unsafe.Pointer(&usr))); r == 0 { return 0 }
	total := kern.v() + usr.v() // kernel time includes idle
	di, dt := idle.v()-lastIdle, total-lastTotal
	first := lastTotal == 0
	lastIdle, lastTotal = idle.v(), total
	if first || dt == 0 { return 0 }
	return int(100 - di*100/dt)
}
func memory() int {
	var m struct {
		len, load uint32
		rest      [7]uint64
	}
	m.len = uint32(unsafe.Sizeof(m))
	pGlobalMemoryStatusEx.Call(uintptr(unsafe.Pointer(&m)))
	return int(m.load)
}
func battery() int {
	var s struct{ ac, flag, pct, sys byte; life, full uint32 }
	if r, _, _ := pGetSystemPowerStatus.Call(uintptr(unsafe.Pointer(&s))); r == 0 || s.flag == 128 || s.pct == 255 { return -1 } // 128: no battery
	return int(s.pct)
}
var lastIn, lastOut uint64
var lastNet time.Time
func network() (int, int) { // kbit/s down and up, Ethernet and Wi-Fi adapters that are up
	var size uint32
	pGetIfTable.Call(0, uintptr(unsafe.Pointer(&size)), 0)
	if size == 0 { return 0, 0 }
	buf := make([]byte, size)
	if r, _, _ := pGetIfTable.Call(uintptr(unsafe.Pointer(&buf[0])), uintptr(unsafe.Pointer(&size)), 0); r != 0 { return 0, 0 }
	n := binary.LittleEndian.Uint32(buf[0:4])
	var in, out uint64
	for i := uint32(0); i < n; i++ {
		row := buf[4+i*860:]
		typ, oper := binary.LittleEndian.Uint32(row[516:]), binary.LittleEndian.Uint32(row[544:])
		if (typ == 6 || typ == 71) && oper >= 4 {
			in += uint64(binary.LittleEndian.Uint32(row[552:])); out += uint64(binary.LittleEndian.Uint32(row[576:]))
		}
	}
	now := time.Now()
	defer func() { lastIn, lastOut, lastNet = in, out, now }()
	if lastNet.IsZero() || in < lastIn || out < lastOut { return 0, 0 }
	t := now.Sub(lastNet).Seconds()
	return int(float64(in-lastIn) * 8 / 1000 / t), int(float64(out-lastOut) * 8 / 1000 / t)
}

// ---- the app in front picks the App dial profile: 0 browser, 1 photo, 2 video, 3 code
func frontProfile() int {
	hw, _, _ := pGetForegroundWindow.Call()
	if hw == 0 { return -1 }
	var pid uint32
	pGetWindowThreadProcess.Call(hw, uintptr(unsafe.Pointer(&pid)))
	h, err := windows.OpenProcess(windows.PROCESS_QUERY_LIMITED_INFORMATION, false, pid)
	if err != nil { return -1 }
	defer windows.CloseHandle(h)
	buf := make([]uint16, 512); n := uint32(len(buf))
	if r, _, _ := pQueryFullProcessName.Call(uintptr(h), 0, uintptr(unsafe.Pointer(&buf[0])), uintptr(unsafe.Pointer(&n))); r == 0 { return -1 }
	exe := strings.ToLower(filepath.Base(windows.UTF16ToString(buf[:n])))
	table := map[int][]string{
		0: {"chrome.exe", "msedge.exe", "firefox.exe", "brave.exe", "opera.exe", "vivaldi.exe", "arc.exe"},
		1: {"photoshop.exe", "lightroom.exe", "affinity photo.exe", "affinity photo 2.exe", "figma.exe", "gimp-2.10.exe", "paintdotnet.exe"},
		2: {"adobe premiere pro.exe", "resolve.exe", "afterfx.exe", "vegas.exe", "clipchamp.exe"},
		3: {"code.exe", "cursor.exe", "devenv.exe", "idea64.exe", "pycharm64.exe", "rider64.exe", "windowsterminal.exe", "sublime_text.exe", "notepad++.exe"},
	}
	for p, list := range table { for _, e := range list { if exe == e { return p } } }
	return -1
}

// ---- tray icon and menu
type notifyIconData struct {
	CbSize           uint32
	HWnd             windows.Handle
	UID              uint32
	UFlags           uint32
	UCallbackMessage uint32
	HIcon            windows.Handle
	SzTip            [128]uint16
	DwState          uint32
	DwStateMask      uint32
	SzInfo           [256]uint16
	UVersion         uint32
	SzInfoTitle      [64]uint16
	DwInfoFlags      uint32
	GuidItem         windows.GUID
	HBalloonIcon     windows.Handle
}

var (
	hwnd        windows.Handle
	nid         notifyIconData
	kn          port
	connected   bool
	settingsAt  time.Time
	taskbarMsg  uintptr
	stateMu     sync.Mutex
)

func loadIcon() windows.Handle { // pick the closest size from the embedded .ico
	want, _, _ := pGetSystemMetrics.Call(49) // SM_CXSMICON
	count := int(binary.LittleEndian.Uint16(iconData[4:6]))
	best, bestDiff := -1, 1<<30
	for i := 0; i < count; i++ {
		e := iconData[6+i*16:]; w := int(e[0]); if w == 0 { w = 256 }
		d := w - int(want); if d < 0 { d = -d * 4 }
		if d < bestDiff { best, bestDiff = i, d }
	}
	e := iconData[6+best*16:]
	size, off := binary.LittleEndian.Uint32(e[8:]), binary.LittleEndian.Uint32(e[12:])
	h, _, _ := pCreateIconFromRes.Call(uintptr(unsafe.Pointer(&iconData[off])), uintptr(size), 1, 0x00030000, want, want, 0)
	return windows.Handle(h)
}
func setTip(s string) {
	stateMu.Lock(); defer stateMu.Unlock()
	copy(nid.SzTip[:], windows.StringToUTF16(s))
	nid.UFlags = 0x4 // NIF_TIP
	pShellNotifyIcon.Call(1, uintptr(unsafe.Pointer(&nid))) // NIM_MODIFY
}
func addTray() {
	nid.CbSize = uint32(unsafe.Sizeof(nid)); nid.HWnd = hwnd; nid.UID = 1
	nid.UFlags = 0x1 | 0x2 | 0x4 // NIF_MESSAGE | NIF_ICON | NIF_TIP
	nid.UCallbackMessage = wmTray; nid.HIcon = loadIcon()
	copy(nid.SzTip[:], windows.StringToUTF16(appName+": looking for the knob"))
	pShellNotifyIcon.Call(0, uintptr(unsafe.Pointer(&nid))) // NIM_ADD
}
func showMenu() {
	m, _, _ := pCreatePopupMenu.Call()
	status := "Looking for the knob…"
	if connected { status = "Knob connected" }
	pAppendMenu.Call(m, 0x1, idStatus, uintptr(unsafe.Pointer(u16(status)))) // MF_GRAYED
	pAppendMenu.Call(m, 0x800, 0, 0)                                           // MF_SEPARATOR
	pAppendMenu.Call(m, 0, idOpen, uintptr(unsafe.Pointer(u16("Knob settings…"))))
	login := uintptr(0)
	if startsAtLogin() { login = 0x8 } // MF_CHECKED
	pAppendMenu.Call(m, login, idLogin, uintptr(unsafe.Pointer(u16("Start at sign-in"))))
	pAppendMenu.Call(m, 0x800, 0, 0)
	pAppendMenu.Call(m, 0, idQuit, uintptr(unsafe.Pointer(u16("Quit Knob Helper"))))
	var pt struct{ x, y int32 }
	pGetCursorPos.Call(uintptr(unsafe.Pointer(&pt)))
	pSetForegroundWindow.Call(uintptr(hwnd))
	cmd, _, _ := pTrackPopupMenu.Call(m, 0x100|0x2, uintptr(pt.x), uintptr(pt.y), 0, uintptr(hwnd), 0) // TPM_RETURNCMD | TPM_RIGHTBUTTON
	pDestroyMenu.Call(m)
	switch cmd {
	case idOpen: openSettings()
	case idLogin: setStartAtLogin(!startsAtLogin())
	case idQuit: pShellNotifyIcon.Call(2, uintptr(unsafe.Pointer(&nid))); pPostQuitMessage.Call(0)
	}
}
func openSettings() {
	if !kn.isOpen() { msgBox("The knob is not connected.\n\nPlug it into this PC with its USB cable.", 0x40); return }
	settingsAt = time.Now(); kn.send("web open")
}
func wndProc(h windows.Handle, msg uint32, w, l uintptr) uintptr {
	switch {
	case msg == wmTray && (l == 0x205 || l == 0x202 || l == 0x7B): showMenu(); return 0 // right click, left click, context menu
	case uintptr(msg) == taskbarMsg && taskbarMsg != 0: addTray(); return 0          // Explorer restarted
	}
	r, _, _ := pDefWindowProc.Call(uintptr(h), uintptr(msg), w, l)
	return r
}

// ---- talking to the knob
func knobLoop() {
	tick := time.NewTicker(2 * time.Second)
	lastApp := -2
	for {
		if !kn.isOpen() {
			connected = false; setTip(appName + ": looking for the knob")
			if name := findPort(); name != "" && kn.open(name) {
				connected = true; setTip(appName + ": knob connected (" + name + ")")
				kn.send("helper hello"); kn.send(fmt.Sprintf("clock %d", time.Now().Unix())); lastApp = -2; resendMeeting()
				go readLoop()
			} else { time.Sleep(3 * time.Second); continue }
		}
		down, up := network()
		kn.send(fmt.Sprintf("stat %d %d %d %d %d", cpu(), memory(), battery(), down, up))
		if p := frontProfile(); p >= 0 && p != lastApp { lastApp = p; kn.send(fmt.Sprintf("app %d", p)) }
		<-tick.C
	}
}
func readLoop() {
	buf := make([]byte, 4096); var pending []byte
	for kn.isOpen() {
		kn.mu.Lock(); h := kn.h; kn.mu.Unlock()
		var n uint32
		if err := windows.ReadFile(h, buf, &n, nil); err != nil { kn.close(); return }
		pending = append(pending, buf[:n]...)
		for {
			i := strings.IndexByte(string(pending), '\n')
			if i < 0 { break }
			line := strings.TrimSpace(string(pending[:i])); pending = pending[i+1:]
			if strings.HasPrefix(line, "HELPER web ") {
				rest := strings.TrimPrefix(line, "HELPER web ")
				if rest == "offline" { go msgBox("The knob is not on Wi-Fi.\n\nSet up Wi-Fi on the knob first: Settings, Wi-Fi.", 0x40) } else if time.Since(settingsAt) < 20*time.Second { settingsAt = time.Time{}; shellOpen(rest) }
			} else if line == "HELPER monitor" { shellOpen("taskmgr.exe")
			} else if line == "HELPER join" { stateMu.Lock(); u := joinURL; stateMu.Unlock(); if u != "" { shellOpen(u) } }
		}
		if len(pending) > 8192 { pending = pending[len(pending)-1024:] }
	}
}

func main() {
	runtime.LockOSThread()
	if offerInstall() { return }
	if _, err := windows.CreateMutex(nil, false, u16("Local\\KnobHelper")); err == windows.ERROR_ALREADY_EXISTS { return } // one copy at a time
	var inst windows.Handle
	windows.GetModuleHandleEx(0, nil, &inst)
	cls := u16("KnobHelperWindow")
	wc := struct {
		size, style                  uint32
		proc                         uintptr
		clsExtra, wndExtra           int32
		inst, icon, cursor, bg       windows.Handle
		menu, class                  *uint16
		iconSm                       windows.Handle
	}{proc: windows.NewCallback(wndProc), inst: inst, class: cls}
	wc.size = uint32(unsafe.Sizeof(wc))
	pRegisterClassEx.Call(uintptr(unsafe.Pointer(&wc)))
	h, _, _ := pCreateWindowEx.Call(0, uintptr(unsafe.Pointer(cls)), uintptr(unsafe.Pointer(u16(appName))), 0, 0, 0, 0, 0, 0, 0, uintptr(inst), 0)
	hwnd = windows.Handle(h)
	taskbarMsg, _, _ = pRegisterWindowMessage.Call(uintptr(unsafe.Pointer(u16("TaskbarCreated"))))
	addTray()
	go knobLoop()
	go meetingLoop()
	var msg struct {
		hwnd          windows.Handle
		message       uint32
		wParam, lParam uintptr
		time          uint32
		pt            struct{ x, y int32 }
		private       uint32
	}
	for {
		r, _, _ := pGetMessage.Call(uintptr(unsafe.Pointer(&msg)), 0, 0, 0)
		if int32(r) <= 0 { break }
		pTranslateMessage.Call(uintptr(unsafe.Pointer(&msg)))
		pDispatchMessage.Call(uintptr(unsafe.Pointer(&msg)))
	}
	kn.close()
}
