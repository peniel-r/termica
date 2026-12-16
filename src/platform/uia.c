/* termica - UI Automation bridge (IP-301). See uia.h. */
#include "uia.h"

#ifndef _WIN32

bool uia_attach(void *hwnd) { (void)hwnd; return false; }
void uia_detach(void) {}
void uia_publish(A11yText *text) { a11y_text_free(text); }
void uia_announce(const char *utf8, const char *activity, bool interrupt)
{
    (void)utf8; (void)activity; (void)interrupt;
}
bool uia_active(void) { return false; }
unsigned uia_request_count(void) { return 0; }
bool uia_take_system_change(void) { return false; }
bool uia_system_high_contrast(A11ySystemColors *colors) { (void)colors; return false; }
bool uia_system_reduced_motion(void) { return false; }

#else

#define COBJMACROS
#include <windows.h>
#include <commctrl.h>
#include <ole2.h>
#include <oleauto.h>
#include <uiautomation.h>

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "i18n.h"

/* Our own copies: libuuid is not linked. */
static const IID K_IID_IUnknown =
    { 0x00000000, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
static const IID K_IID_Simple =
    { 0xd6dd68d1, 0x86fd, 0x4332, { 0x86, 0x66, 0x9a, 0xbe, 0xde, 0xa2, 0xd2, 0x4c } };
static const IID K_IID_TextProvider =
    { 0x3589c92c, 0x63f3, 0x4367, { 0x99, 0xbb, 0xad, 0xa6, 0x53, 0xb7, 0x7c, 0xf2 } };
static const IID K_IID_TextRange =
    { 0x5347ad7b, 0xc355, 0x46f8, { 0xaf, 0xf5, 0x90, 0x90, 0x33, 0x58, 0x2f, 0x63 } };

#define SUBCLASS_ID 0x7E11A0u

/* A published model, shared with the ranges made from it. */
typedef struct Snap {
    atomic_long refs;
    A11yText   *t;
} Snap;

static void snap_ref(Snap *s)
{
    atomic_fetch_add(&s->refs, 1);
}

static void snap_unref(Snap *s)
{
    if (s && atomic_fetch_sub(&s->refs, 1) == 1) {
        a11y_text_free(s->t);
        free(s);
    }
}

typedef struct Provider {
    IRawElementProviderSimple simple;
    ITextProvider             text;
} Provider;

static struct {
    SRWLOCK     lock;
    HWND        hwnd;
    Snap       *snap;
    Provider    provider;
    atomic_uint requests;
    atomic_bool system_changed;
    atomic_bool active;
} G = { .lock = SRWLOCK_INIT };

static Snap *current_snap(void)
{
    Snap *s;

    AcquireSRWLockShared(&G.lock);
    s = G.snap;
    if (s)
        snap_ref(s);
    ReleaseSRWLockShared(&G.lock);
    return s;
}

/* An empty model, for a client that asks before the first publish. */
static Snap *snap_or_empty(void)
{
    Snap *s = current_snap();

    if (!s) {
        s = calloc(1, sizeof *s);
        if (!s)
            return NULL;
        s->t = a11y_text_build("", 0, 0, 0, -1, 0, -1, 0);
        if (!s->t) {
            free(s);
            return NULL;
        }
        atomic_init(&s->refs, 1);
    }
    return s;
}

static BSTR bstr_utf8(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    BSTR b;

    if (n <= 0)
        return SysAllocString(L"");
    b = SysAllocStringLen(NULL, (UINT)(n - 1));
    if (b)
        MultiByteToWideChar(CP_UTF8, 0, s, -1, b, n);
    return b;
}

/* ---- text ranges --------------------------------------------------------- */

typedef struct Range {
    ITextRangeProvider iface;
    atomic_long        refs;
    Snap              *snap;
    int                start, end;
} Range;

static const ITextRangeProviderVtbl RANGE_VTBL;

static Range *range_of(ITextRangeProvider *p)
{
    return p && p->lpVtbl == &RANGE_VTBL ? (Range *)p : NULL;
}

static ITextRangeProvider *range_new(Snap *snap, int start, int end)
{
    Range *r = calloc(1, sizeof *r);

    if (!r)
        return NULL;
    r->iface.lpVtbl = (ITextRangeProviderVtbl *)&RANGE_VTBL;
    atomic_init(&r->refs, 1);
    snap_ref(snap);
    r->snap = snap;
    if (start < 0)
        start = 0;
    if (end > snap->t->length)
        end = snap->t->length;
    if (end < start)
        end = start;
    r->start = start;
    r->end = end;
    return &r->iface;
}

static HRESULT STDMETHODCALLTYPE range_qi(ITextRangeProvider *This, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &K_IID_IUnknown) || IsEqualIID(riid, &K_IID_TextRange)) {
        *out = This;
        ITextRangeProvider_AddRef(This);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE range_addref(ITextRangeProvider *This)
{
    return (ULONG)(atomic_fetch_add(&((Range *)This)->refs, 1) + 1);
}

static ULONG STDMETHODCALLTYPE range_release(ITextRangeProvider *This)
{
    Range *r = (Range *)This;
    long n = atomic_fetch_sub(&r->refs, 1) - 1;

    if (n == 0) {
        snap_unref(r->snap);
        free(r);
    }
    return (ULONG)n;
}

static HRESULT STDMETHODCALLTYPE range_clone(ITextRangeProvider *This, ITextRangeProvider **out)
{
    Range *r = (Range *)This;

    if (!out)
        return E_POINTER;
    *out = range_new(r->snap, r->start, r->end);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE range_compare(ITextRangeProvider *This, ITextRangeProvider *other,
                                               WINBOOL *out)
{
    Range *a = (Range *)This, *b = range_of(other);

    if (!out)
        return E_POINTER;
    if (!b)
        return E_INVALIDARG;
    *out = a->start == b->start && a->end == b->end && a11y_text_same(a->snap->t, b->snap->t);
    return S_OK;
}

static int endpoint(const Range *r, enum TextPatternRangeEndpoint e)
{
    return e == TextPatternRangeEndpoint_Start ? r->start : r->end;
}

static void set_endpoint(Range *r, enum TextPatternRangeEndpoint e, int pos)
{
    if (pos < 0)
        pos = 0;
    if (pos > r->snap->t->length)
        pos = r->snap->t->length;
    if (e == TextPatternRangeEndpoint_Start) {
        r->start = pos;
        if (r->end < pos)
            r->end = pos;
    } else {
        r->end = pos;
        if (r->start > pos)
            r->start = pos;
    }
}

static HRESULT STDMETHODCALLTYPE range_compare_endpoints(ITextRangeProvider *This,
                                                         enum TextPatternRangeEndpoint e,
                                                         ITextRangeProvider *target,
                                                         enum TextPatternRangeEndpoint te,
                                                         int *out)
{
    Range *b = range_of(target);

    if (!out)
        return E_POINTER;
    if (!b)
        return E_INVALIDARG;
    *out = endpoint((Range *)This, e) - endpoint(b, te);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE range_expand(ITextRangeProvider *This, enum TextUnit unit)
{
    Range *r = (Range *)This;
    int s, e;

    a11y_unit_bounds(r->snap->t, r->start, (A11yUnit)unit, &s, &e);
    r->start = s;
    r->end = e;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE range_find_attribute(ITextRangeProvider *This, TEXTATTRIBUTEID id,
                                                      VARIANT val, WINBOOL backward,
                                                      ITextRangeProvider **out)
{
    (void)This; (void)id; (void)val; (void)backward;
    if (!out)
        return E_POINTER;
    *out = NULL;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE range_find_text(ITextRangeProvider *This, BSTR text,
                                                 WINBOOL backward, WINBOOL ignore_case,
                                                 ITextRangeProvider **out)
{
    Range *r = (Range *)This;
    const uint16_t *hay = r->snap->t->text;
    int n = text ? (int)SysStringLen(text) : 0;

    if (!out)
        return E_POINTER;
    *out = NULL;
    if (n == 0 || n > r->end - r->start)
        return S_OK;
    for (int k = 0; k <= r->end - r->start - n; k++) {
        int at = backward ? r->end - n - k : r->start + k;
        bool hit = true;
        for (int i = 0; i < n && hit; i++) {
            wchar_t a = (wchar_t)hay[at + i], b = text[i];
            hit = ignore_case ? towlower(a) == towlower(b) : a == b;
        }
        if (hit) {
            *out = range_new(r->snap, at, at + n);
            return *out ? S_OK : E_OUTOFMEMORY;
        }
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE range_get_attribute(ITextRangeProvider *This, TEXTATTRIBUTEID id,
                                                     VARIANT *out)
{
    (void)This;
    if (!out)
        return E_POINTER;
    VariantInit(out);
    if (id == UIA_IsReadOnlyAttributeId) {
        out->vt = VT_BOOL;
        out->boolVal = VARIANT_TRUE;
        return S_OK;
    }
    out->vt = VT_UNKNOWN;
    return UiaGetReservedNotSupportedValue(&out->punkVal);
}

static HRESULT STDMETHODCALLTYPE range_rects(ITextRangeProvider *This, SAFEARRAY **out)
{
    (void)This;
    if (!out)
        return E_POINTER;
    *out = SafeArrayCreateVector(VT_R8, 0, 0);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE range_enclosing(ITextRangeProvider *This,
                                                 IRawElementProviderSimple **out)
{
    (void)This;
    if (!out)
        return E_POINTER;
    *out = &G.provider.simple;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE range_get_text(ITextRangeProvider *This, int max, BSTR *out)
{
    Range *r = (Range *)This;
    int n = r->end - r->start;

    if (!out)
        return E_POINTER;
    if (max >= 0 && n > max)
        n = max;
    *out = SysAllocStringLen((const OLECHAR *)(r->snap->t->text + r->start), (UINT)n);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE range_move(ITextRangeProvider *This, enum TextUnit unit,
                                            int count, int *out)
{
    Range *r = (Range *)This;
    const A11yText *t = r->snap->t;
    bool degenerate = r->start == r->end;
    int s, e, pos = r->start, moved = 0;

    if (!out)
        return E_POINTER;
    if (count != 0) {
        if (!degenerate) {
            a11y_unit_bounds(t, r->start, (A11yUnit)unit, &s, &e);
            pos = s;
        }
        pos = a11y_move_by_unit(t, pos, (A11yUnit)unit, count, &moved);
        if (degenerate || moved == 0) {
            if (degenerate)
                r->start = r->end = pos;
        } else {
            a11y_unit_bounds(t, pos, (A11yUnit)unit, &s, &e);
            r->start = s;
            r->end = e;
        }
    }
    *out = moved;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE range_move_endpoint(ITextRangeProvider *This,
                                                     enum TextPatternRangeEndpoint e,
                                                     enum TextUnit unit, int count, int *out)
{
    Range *r = (Range *)This;
    int moved = 0;
    int pos = a11y_move_by_unit(r->snap->t, endpoint(r, e), (A11yUnit)unit, count, &moved);

    if (!out)
        return E_POINTER;
    set_endpoint(r, e, pos);
    *out = moved;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE range_move_endpoint_by_range(ITextRangeProvider *This,
                                                              enum TextPatternRangeEndpoint e,
                                                              ITextRangeProvider *target,
                                                              enum TextPatternRangeEndpoint te)
{
    Range *b = range_of(target);

    if (!b)
        return E_INVALIDARG;
    set_endpoint((Range *)This, e, endpoint(b, te));
    return S_OK;
}

/* Selecting from a screen reader is not supported: copy mode is the
 * keyboard selection. Accepting the call keeps readers' caret moves quiet. */
static HRESULT STDMETHODCALLTYPE range_select(ITextRangeProvider *This)
{
    (void)This;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE range_not_supported(ITextRangeProvider *This)
{
    (void)This;
    return UIA_E_INVALIDOPERATION;
}

static HRESULT STDMETHODCALLTYPE range_scroll(ITextRangeProvider *This, WINBOOL top)
{
    (void)This; (void)top;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE range_children(ITextRangeProvider *This, SAFEARRAY **out)
{
    (void)This;
    if (!out)
        return E_POINTER;
    *out = SafeArrayCreateVector(VT_UNKNOWN, 0, 0);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static const ITextRangeProviderVtbl RANGE_VTBL = {
    .QueryInterface = range_qi,
    .AddRef = range_addref,
    .Release = range_release,
    .Clone = range_clone,
    .Compare = range_compare,
    .CompareEndpoints = range_compare_endpoints,
    .ExpandToEnclosingUnit = range_expand,
    .FindAttribute = range_find_attribute,
    .FindText = range_find_text,
    .GetAttributeValue = range_get_attribute,
    .GetBoundingRectangles = range_rects,
    .GetEnclosingElement = range_enclosing,
    .GetText = range_get_text,
    .Move = range_move,
    .MoveEndpointByUnit = range_move_endpoint,
    .MoveEndpointByRange = range_move_endpoint_by_range,
    .Select = range_select,
    .AddToSelection = range_not_supported,
    .RemoveFromSelection = range_not_supported,
    .ScrollIntoView = range_scroll,
    .GetChildren = range_children,
};

/* ---- the element and its text pattern ------------------------------------ */

static HRESULT STDMETHODCALLTYPE simple_qi(IRawElementProviderSimple *This, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &K_IID_IUnknown) || IsEqualIID(riid, &K_IID_Simple)) {
        *out = &G.provider.simple;
        return S_OK;
    }
    if (IsEqualIID(riid, &K_IID_TextProvider)) {
        *out = &G.provider.text;
        return S_OK;
    }
    (void)This;
    *out = NULL;
    return E_NOINTERFACE;
}

/* The provider is static: it lives as long as the process. */
static ULONG STDMETHODCALLTYPE simple_addref(IRawElementProviderSimple *This)
{
    (void)This;
    return 2;
}

static ULONG STDMETHODCALLTYPE simple_release(IRawElementProviderSimple *This)
{
    (void)This;
    return 1;
}

static HRESULT STDMETHODCALLTYPE simple_options(IRawElementProviderSimple *This,
                                                enum ProviderOptions *out)
{
    (void)This;
    if (!out)
        return E_POINTER;
    *out = ProviderOptions_ServerSideProvider;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE simple_pattern(IRawElementProviderSimple *This, PATTERNID id,
                                                IUnknown **out)
{
    (void)This;
    if (!out)
        return E_POINTER;
    *out = id == UIA_TextPatternId ? (IUnknown *)&G.provider.text : NULL;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE simple_property(IRawElementProviderSimple *This, PROPERTYID id,
                                                 VARIANT *out)
{
    (void)This;
    if (!out)
        return E_POINTER;
    VariantInit(out);
    switch (id) {
    case UIA_ControlTypePropertyId:
        out->vt = VT_I4;
        out->lVal = UIA_DocumentControlTypeId;
        break;
    case UIA_NamePropertyId: {
        Snap *s = current_snap();
        out->vt = VT_BSTR;
        out->bstrVal = bstr_utf8(s && s->t->name[0] ? s->t->name : "termica");
        snap_unref(s);
        break;
    }
    case UIA_LocalizedControlTypePropertyId:
        out->vt = VT_BSTR;
        out->bstrVal = bstr_utf8(TR("terminal"));
        break;
    case UIA_AutomationIdPropertyId:
        out->vt = VT_BSTR;
        out->bstrVal = SysAllocString(L"TermicaTerminal");
        break;
    case UIA_ClassNamePropertyId:
        out->vt = VT_BSTR;
        out->bstrVal = SysAllocString(L"TermicaTerminal");
        break;
    case UIA_FrameworkIdPropertyId:
        out->vt = VT_BSTR;
        out->bstrVal = SysAllocString(L"termica");
        break;
    case UIA_IsKeyboardFocusablePropertyId:
    case UIA_IsTextPatternAvailablePropertyId:
        out->vt = VT_BOOL;
        out->boolVal = VARIANT_TRUE;
        break;
    case UIA_HasKeyboardFocusPropertyId:
        out->vt = VT_BOOL;
        out->boolVal = GetForegroundWindow() == G.hwnd ? VARIANT_TRUE : VARIANT_FALSE;
        break;
    default:
        break;   /* VT_EMPTY: the host HWND provider answers */
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE simple_host(IRawElementProviderSimple *This,
                                             IRawElementProviderSimple **out)
{
    (void)This;
    if (!out)
        return E_POINTER;
    return UiaHostProviderFromHwnd(G.hwnd, out);
}

static const IRawElementProviderSimpleVtbl SIMPLE_VTBL = {
    .QueryInterface = simple_qi,
    .AddRef = simple_addref,
    .Release = simple_release,
    .get_ProviderOptions = simple_options,
    .GetPatternProvider = simple_pattern,
    .GetPropertyValue = simple_property,
    .get_HostRawElementProvider = simple_host,
};

static HRESULT STDMETHODCALLTYPE text_qi(ITextProvider *This, REFIID riid, void **out)
{
    (void)This;
    return simple_qi(&G.provider.simple, riid, out);
}

static ULONG STDMETHODCALLTYPE text_addref(ITextProvider *This)
{
    (void)This;
    return 2;
}

static ULONG STDMETHODCALLTYPE text_release(ITextProvider *This)
{
    (void)This;
    return 1;
}

static HRESULT one_range(Snap *s, int start, int end, SAFEARRAY **out)
{
    ITextRangeProvider *r = range_new(s, start, end);
    LONG index = 0;
    HRESULT hr;

    if (!r)
        return E_OUTOFMEMORY;
    *out = SafeArrayCreateVector(VT_UNKNOWN, 0, 1);
    if (!*out) {
        ITextRangeProvider_Release(r);
        return E_OUTOFMEMORY;
    }
    hr = SafeArrayPutElement(*out, &index, (IUnknown *)r);
    ITextRangeProvider_Release(r);
    return hr;
}

static HRESULT STDMETHODCALLTYPE text_selection(ITextProvider *This, SAFEARRAY **out)
{
    Snap *s = snap_or_empty();
    HRESULT hr;

    (void)This;
    if (!out)
        return E_POINTER;
    if (!s)
        return E_OUTOFMEMORY;
    hr = one_range(s, s->t->sel_start, s->t->sel_end, out);
    snap_unref(s);
    return hr;
}

static HRESULT STDMETHODCALLTYPE text_visible(ITextProvider *This, SAFEARRAY **out)
{
    Snap *s = snap_or_empty();
    HRESULT hr;

    (void)This;
    if (!out)
        return E_POINTER;
    if (!s)
        return E_OUTOFMEMORY;
    hr = one_range(s, 0, s->t->length, out);
    snap_unref(s);
    return hr;
}

static HRESULT STDMETHODCALLTYPE text_document(ITextProvider *This, ITextRangeProvider **out)
{
    Snap *s = snap_or_empty();

    (void)This;
    if (!out)
        return E_POINTER;
    if (!s)
        return E_OUTOFMEMORY;
    *out = range_new(s, 0, s->t->length);
    snap_unref(s);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE text_from_child(ITextProvider *This,
                                                 IRawElementProviderSimple *child,
                                                 ITextRangeProvider **out)
{
    (void)child;
    return text_document(This, out);
}

/* Without per-cell rectangles, a point maps to the caret. */
static HRESULT STDMETHODCALLTYPE text_from_point(ITextProvider *This, struct UiaPoint point,
                                                 ITextRangeProvider **out)
{
    Snap *s = snap_or_empty();

    (void)This; (void)point;
    if (!out)
        return E_POINTER;
    if (!s)
        return E_OUTOFMEMORY;
    *out = range_new(s, s->t->caret, s->t->caret);
    snap_unref(s);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE text_supported(ITextProvider *This,
                                                enum SupportedTextSelection *out)
{
    (void)This;
    if (!out)
        return E_POINTER;
    *out = SupportedTextSelection_Single;
    return S_OK;
}

static const ITextProviderVtbl TEXT_VTBL = {
    .QueryInterface = text_qi,
    .AddRef = text_addref,
    .Release = text_release,
    .GetSelection = text_selection,
    .GetVisibleRanges = text_visible,
    .RangeFromChild = text_from_child,
    .RangeFromPoint = text_from_point,
    .get_DocumentRange = text_document,
    .get_SupportedTextSelection = text_supported,
};

/* ---- window hook --------------------------------------------------------- */

static LRESULT CALLBACK uia_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
                                 UINT_PTR id, DWORD_PTR data)
{
    (void)id; (void)data;
    switch (msg) {
    case WM_GETOBJECT:
        if ((LONG)lparam == UiaRootObjectId) {
            atomic_fetch_add(&G.requests, 1);
            atomic_store(&G.active, true);
            return UiaReturnRawElementProvider(hwnd, wparam, lparam, &G.provider.simple);
        }
        break;
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
        atomic_store(&G.system_changed, true);
        break;
    case WM_NCDESTROY:
        UiaReturnRawElementProvider(hwnd, 0, 0, NULL);
        RemoveWindowSubclass(hwnd, uia_proc, SUBCLASS_ID);
        break;
    default:
        break;
    }
    return DefSubclassProc(hwnd, msg, wparam, lparam);
}

bool uia_attach(void *hwnd)
{
    G.provider.simple.lpVtbl = (IRawElementProviderSimpleVtbl *)&SIMPLE_VTBL;
    G.provider.text.lpVtbl = (ITextProviderVtbl *)&TEXT_VTBL;
    G.hwnd = (HWND)hwnd;
    return hwnd && SetWindowSubclass((HWND)hwnd, uia_proc, SUBCLASS_ID, 0);
}

void uia_detach(void)
{
    Snap *old;

    if (G.hwnd) {
        RemoveWindowSubclass(G.hwnd, uia_proc, SUBCLASS_ID);
        if (atomic_load(&G.active))
            UiaDisconnectProvider(&G.provider.simple);
    }
    AcquireSRWLockExclusive(&G.lock);
    old = G.snap;
    G.snap = NULL;
    ReleaseSRWLockExclusive(&G.lock);
    snap_unref(old);
}

bool uia_active(void)
{
    return atomic_load(&G.active);
}

unsigned uia_request_count(void)
{
    return atomic_load(&G.requests);
}

void uia_publish(A11yText *text)
{
    Snap *next, *old;
    bool text_changed, selection_changed;

    if (!text)
        return;
    next = calloc(1, sizeof *next);
    if (!next) {
        a11y_text_free(text);
        return;
    }
    next->t = text;
    atomic_init(&next->refs, 1);
    AcquireSRWLockExclusive(&G.lock);
    old = G.snap;
    G.snap = next;
    ReleaseSRWLockExclusive(&G.lock);
    text_changed = !old || !a11y_text_same(old->t, text);
    selection_changed = !old || old->t->sel_start != text->sel_start ||
                        old->t->sel_end != text->sel_end;
    if (old && strcmp(old->t->name, text->name) != 0 && UiaClientsAreListening()) {
        VARIANT was, now;
        VariantInit(&was);
        VariantInit(&now);
        was.vt = now.vt = VT_BSTR;
        was.bstrVal = bstr_utf8(old->t->name);
        now.bstrVal = bstr_utf8(text->name);
        UiaRaiseAutomationPropertyChangedEvent(&G.provider.simple, UIA_NamePropertyId, was, now);
        VariantClear(&was);
        VariantClear(&now);
    }
    snap_unref(old);
    if (!atomic_load(&G.active) || !UiaClientsAreListening())
        return;
    if (text_changed)
        UiaRaiseAutomationEvent(&G.provider.simple, UIA_Text_TextChangedEventId);
    if (selection_changed || text_changed)
        UiaRaiseAutomationEvent(&G.provider.simple, UIA_Text_TextSelectionChangedEventId);
}

void uia_announce(const char *utf8, const char *activity, bool interrupt)
{
    BSTR text, id;

    if (!utf8 || !utf8[0] || !atomic_load(&G.active) || !UiaClientsAreListening())
        return;
    text = bstr_utf8(utf8);
    id = bstr_utf8(activity ? activity : "termica");
    if (text && id)
        UiaRaiseNotificationEvent(&G.provider.simple, NotificationKind_Other,
                                  interrupt ? NotificationProcessing_ImportantMostRecent
                                            : NotificationProcessing_All,
                                  text, id);
    SysFreeString(text);
    SysFreeString(id);
}

bool uia_take_system_change(void)
{
    return atomic_exchange(&G.system_changed, false);
}

static ColorRgb sys_rgb(int index)
{
    DWORD c = GetSysColor(index);
    return (ColorRgb){ GetRValue(c), GetGValue(c), GetBValue(c) };
}

bool uia_system_high_contrast(A11ySystemColors *colors)
{
    HIGHCONTRASTW hc = { .cbSize = sizeof hc };

    if (!SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0) ||
        !(hc.dwFlags & HCF_HIGHCONTRASTON))
        return false;
    if (colors) {
        colors->foreground = sys_rgb(COLOR_WINDOWTEXT);
        colors->background = sys_rgb(COLOR_WINDOW);
        colors->selection_fg = sys_rgb(COLOR_HIGHLIGHTTEXT);
        colors->selection_bg = sys_rgb(COLOR_HIGHLIGHT);
        colors->accent = sys_rgb(COLOR_HOTLIGHT);
    }
    return true;
}

bool uia_system_reduced_motion(void)
{
    BOOL animate = TRUE;

    if (!SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0))
        return false;
    return !animate;
}

#endif /* _WIN32 */
