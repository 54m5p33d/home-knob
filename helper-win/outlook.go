//go:build windows

// The next meeting from classic Outlook, through its own automation (COM) interface, with no PowerShell and no add-ins.
// Only reads while Outlook is already running; never starts it. The new Outlook ("olk.exe") has no such interface.
package main

import (
	"fmt"
	"math"
	"regexp"
	"runtime"
	"strings"
	"syscall"
	"time"
	"unsafe"

	"golang.org/x/sys/windows"
)

var (
	ole32    = windows.NewLazySystemDLL("ole32.dll")
	oleaut32 = windows.NewLazySystemDLL("oleaut32.dll")

	pCoInitializeEx    = ole32.NewProc("CoInitializeEx")
	pCLSIDFromProgID   = ole32.NewProc("CLSIDFromProgID")
	pGetActiveObject   = oleaut32.NewProc("GetActiveObject")
	pSysAllocString    = oleaut32.NewProc("SysAllocString")
	pSysFreeString     = oleaut32.NewProc("SysFreeString")
	pVariantClear      = oleaut32.NewProc("VariantClear")
	pGetDateFormatEx   = kernel32.NewProc("GetDateFormatEx")
	pGetTimeFormatEx   = kernel32.NewProc("GetTimeFormatEx")
	iidIDispatch       = windows.GUID{Data1: 0x00020400, Data4: [8]byte{0xC0, 0, 0, 0, 0, 0, 0, 0x46}}
	iidNull            windows.GUID
)

type variant struct {
	vt       uint16
	_        [6]byte
	val, val2 uintptr
}

const (
	vtEmpty    = 0
	vtI4       = 3
	vtDate     = 7
	vtBSTR     = 8
	vtDispatch = 9
	vtBool     = 11
)

// ---- a minimal IDispatch: properties and methods by name
type disp struct{ p uintptr }

func (d disp) vtbl(i int) uintptr { return *(*uintptr)(unsafe.Pointer(*(*uintptr)(unsafe.Pointer(d.p)) + uintptr(i)*unsafe.Sizeof(uintptr(0)))) }
func (d disp) release() { if d.p != 0 { syscall.SyscallN(d.vtbl(2), d.p) } }
func (d disp) call(flags uint16, name string, args ...variant) (variant, bool) {
	var res variant
	if d.p == 0 { return res, false }
	n := u16(name); var id int32
	if hr, _, _ := syscall.SyscallN(d.vtbl(5), d.p, uintptr(unsafe.Pointer(&iidNull)), uintptr(unsafe.Pointer(&n)), 1, 0x400, uintptr(unsafe.Pointer(&id))); hr != 0 { return res, false }
	rev := make([]variant, len(args)) // arguments go in reverse order
	for i, a := range args { rev[len(args)-1-i] = a }
	type params struct {
		args   *variant
		named  *int32
		n, nn  uint32
	}
	p := params{n: uint32(len(rev))}
	if len(rev) > 0 { p.args = &rev[0] }
	put := int32(-3) // DISPID_PROPERTYPUT
	if flags == 4 { p.named = &put; p.nn = 1 }
	hr, _, _ := syscall.SyscallN(d.vtbl(6), d.p, uintptr(id), uintptr(unsafe.Pointer(&iidNull)), 0x400, uintptr(flags), uintptr(unsafe.Pointer(&p)), uintptr(unsafe.Pointer(&res)), 0, 0)
	for i := range rev { if rev[i].vt == vtBSTR { pSysFreeString.Call(rev[i].val) } }
	return res, hr == 0
}
func (d disp) get(name string, args ...variant) (variant, bool) { return d.call(2|1, name, args...) }
func (d disp) obj(name string, args ...variant) disp {
	v, ok := d.get(name, args...)
	if !ok || v.vt != vtDispatch { pVariantClear.Call(uintptr(unsafe.Pointer(&v))); return disp{} }
	return disp{v.val}
}
func (d disp) str(name string) string {
	v, ok := d.get(name)
	defer pVariantClear.Call(uintptr(unsafe.Pointer(&v)))
	if !ok || v.vt != vtBSTR || v.val == 0 { return "" }
	return windows.UTF16PtrToString((*uint16)(unsafe.Pointer(v.val)))
}
func (d disp) num(name string) (float64, uint16) {
	v, ok := d.get(name)
	if !ok { return 0, 0 }
	if v.vt == vtDate { return math.Float64frombits(uint64(v.val)), vtDate }
	return float64(int32(v.val)), v.vt
}
func bstr(s string) variant { p, _, _ := pSysAllocString.Call(uintptr(unsafe.Pointer(u16(s)))); return variant{vt: vtBSTR, val: p} }
func i4(n int32) variant  { return variant{vt: vtI4, val: uintptr(uint32(n))} }
func boolv(b bool) variant { v := variant{vt: vtBool}; if b { v.val = 0xFFFF }; return v }

// OLE dates count days from 1899-12-30, in local time.
func oleTime(d float64) time.Time {
	day := math.Floor(d); secs := math.Round((d - day) * 86400)
	return time.Date(1899, 12, 30, 0, 0, 0, 0, time.Local).AddDate(0, 0, int(day)).Add(time.Duration(secs) * time.Second)
}
// Outlook's Restrict wants dates the way this user's Windows writes them: short date, then h:mm AM/PM.
func localDate(t time.Time) string {
	st := windows.Systemtime{Year: uint16(t.Year()), Month: uint16(t.Month()), Day: uint16(t.Day()), Hour: uint16(t.Hour()), Minute: uint16(t.Minute())}
	d := make([]uint16, 80); tm := make([]uint16, 40)
	pGetDateFormatEx.Call(0, 1, uintptr(unsafe.Pointer(&st)), 0, uintptr(unsafe.Pointer(&d[0])), 80, 0) // DATE_SHORTDATE, user locale
	pGetTimeFormatEx.Call(0, 0, uintptr(unsafe.Pointer(&st)), uintptr(unsafe.Pointer(u16("h:mm tt"))), uintptr(unsafe.Pointer(&tm[0])), 40)
	return windows.UTF16ToString(d) + " " + windows.UTF16ToString(tm)
}

var meetingLink = regexp.MustCompile(`https://(teams\.microsoft\.com/l/meetup-join/[^\s<>"]+|teams\.live\.com/meet/[^\s<>"]+|[\w.-]*zoom\.us/j/[^\s<>"]+|meet\.google\.com/[a-z-]+|[\w.-]*webex\.com/[^\s<>"]+)`)

type meeting struct {
	title      string
	start, end time.Time
	join       string
}

// nextMeeting returns the next meeting today or early tomorrow that is not all-day and not declined.
// ok is false when Outlook is not running or could not be read.
func nextMeeting() (m *meeting, ok bool) {
	var clsid windows.GUID
	if hr, _, _ := pCLSIDFromProgID.Call(uintptr(unsafe.Pointer(u16("Outlook.Application"))), uintptr(unsafe.Pointer(&clsid))); hr != 0 { return nil, false }
	var unk uintptr
	if hr, _, _ := pGetActiveObject.Call(uintptr(unsafe.Pointer(&clsid)), 0, uintptr(unsafe.Pointer(&unk))); hr != 0 || unk == 0 { return nil, false } // Outlook not open: never start it
	u := disp{unk}; var app disp
	syscall.SyscallN(u.vtbl(0), unk, uintptr(unsafe.Pointer(&iidIDispatch)), uintptr(unsafe.Pointer(&app.p))); u.release()
	defer app.release()
	ns := app.obj("GetNamespace", bstr("MAPI")); defer ns.release()
	cal := ns.obj("GetDefaultFolder", i4(9)); defer cal.release() // olFolderCalendar
	items := cal.obj("Items"); defer items.release()
	if items.p == 0 { return nil, false }
	items.call(1, "Sort", bstr("[Start]"))
	items.call(4, "IncludeRecurrences", boolv(true)) // repeating meetings as single occurrences
	now := time.Now(); day := time.Date(now.Year(), now.Month(), now.Day(), 0, 0, 0, 0, time.Local)
	filter := "[Start] < '" + localDate(day.Add(36*time.Hour)) + "' AND [End] > '" + localDate(now) + "'"
	found := items.obj("Restrict", bstr(filter)); defer found.release()
	if found.p == 0 { return nil, false }
	it := found.obj("GetFirst")
	for i := 0; it.p != 0 && i < 60; i++ {
		all, _ := it.num("AllDayEvent"); resp, _ := it.num("ResponseStatus"); s, st := it.num("Start"); e, et := it.num("End")
		if all == 0 && resp != 4 && st == vtDate && et == vtDate { // 4: declined
			start, end := oleTime(s), oleTime(e)
			if end.After(now) {
				m = &meeting{title: it.str("Subject"), start: start, end: end}
				if l := meetingLink.FindString(it.str("Location")); l != "" { m.join = l } else { m.join = meetingLink.FindString(it.str("Body")) }
				it.release(); return m, true
			}
		}
		next := found.obj("GetNext"); it.release(); it = next
	}
	it.release()
	return nil, true
}
func clean(s string) string { return strings.Join(strings.Fields(s), " ") }

// meetingLoop reads Outlook once a minute on one fixed thread (COM needs that) and tells the knob when the next meeting changes.
var joinURL string
var lastEvt string
func meetingLoop() {
	runtime.LockOSThread()
	pCoInitializeEx.Call(0, 2) // apartment threaded, as Outlook expects
	for {
		m, ok := nextMeeting()
		msg := "evt none"
		if ok && m != nil {
			title := clean(m.title); if title == "" { title = "Busy" }; if len(title) > 80 { title = title[:80] }
			j := 0; if m.join != "" { j = 1 }
			msg = fmt.Sprintf("evt %d %d %d %s", m.start.Unix(), m.end.Unix(), j, title)
			stateMu.Lock(); joinURL = m.join; stateMu.Unlock()
		} else { stateMu.Lock(); joinURL = ""; stateMu.Unlock() }
		if !ok { msg = "evt none" }
		stateMu.Lock(); changed := msg != lastEvt; lastEvt = msg; stateMu.Unlock()
		if changed && kn.isOpen() { kn.send(msg) }
		time.Sleep(60 * time.Second)
	}
}
func resendMeeting() { stateMu.Lock(); m := lastEvt; stateMu.Unlock(); if m != "" { kn.send(m) } }
