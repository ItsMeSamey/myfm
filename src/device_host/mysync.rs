//! Exact installed shared library capability. MyFM local functions do not
//! depend on provider availability, and linked commands have no CLI fallback.
use super::{Result, hex64};
use serde_json::Value;
use std::{
    ffi::c_void,
    io,
    ptr::{self, NonNull},
};
type Status = i32;
type ClientOpen = unsafe extern "C" fn(*mut c_void, *mut *mut c_void, *mut Identity) -> Status;
type Free = unsafe extern "C" fn(*mut c_void);
type HostOpen =
    unsafe extern "C" fn(*const c_void, *mut c_void, *mut *mut c_void, *mut *mut c_void) -> Status;
type HostNext = unsafe extern "C" fn(*const c_void, *mut c_void, *mut *mut c_void) -> Status;
type HostReply =
    unsafe extern "C" fn(*const c_void, *mut c_void, u64, Slice, Slice, *mut *mut c_void) -> Status;
type View = unsafe extern "C" fn(*const c_void) -> Slice;
#[repr(C)]
struct Identity {
    account: [u8; 64],
    device: [u8; 64],
}
#[repr(C)]
#[derive(Clone, Copy)]
struct Slice {
    data: *const u8,
    len: usize,
}
impl Slice {
    fn borrow(bytes: &[u8]) -> Self {
        Self {
            data: if bytes.is_empty() {
                ptr::null()
            } else {
                bytes.as_ptr()
            },
            len: bytes.len(),
        }
    }
}
fn failure(message: impl Into<String>) -> Box<dyn std::error::Error> {
    io::Error::other(message.into()).into()
}
// Exact installed mysync.h ABI. The linker records the provider's
// versioned SONAME; no process, fallback library, or duplicated implementation.
#[link(name = "mysync", kind = "dylib")]
unsafe extern "C" {
    fn mysync_v1_abi_version() -> u32;
    fn mysync_v1_client_open(cancel: *mut c_void, out: *mut *mut c_void, identity: *mut Identity) -> Status;
    fn mysync_v1_client_free(client: *mut c_void);
    fn mysync_v1_folder_host_open(client: *const c_void, cancel: *mut c_void, host: *mut *mut c_void, error: *mut *mut c_void) -> Status;
    fn mysync_v1_folder_host_next(host: *const c_void, cancel: *mut c_void, frame: *mut *mut c_void) -> Status;
    fn mysync_v1_folder_host_reply(host: *const c_void, cancel: *mut c_void, id: u64, metadata: Slice, raw: Slice, frame: *mut *mut c_void) -> Status;
    fn mysync_v1_folder_host_free(host: *mut c_void);
    fn mysync_v1_folder_frame_header(frame: *const c_void) -> Slice;
    fn mysync_v1_folder_frame_raw(frame: *const c_void) -> Slice;
    fn mysync_v1_folder_frame_free(frame: *mut c_void);
}
pub(super) struct Api {
    client_open: ClientOpen,
    client_free: Free,
    host_open: HostOpen,
    host_next: HostNext,
    host_reply: HostReply,
    host_free: Free,
    frame_header: View,
    frame_raw: View,
    frame_free: Free,
}
impl Api {
    pub(super) fn load() -> Result<Self> {
        if unsafe { mysync_v1_abi_version() } != 1 {
            return Err(failure("Installed MySync library ABI is unsupported"));
        }
        let api = Self {
            client_open: mysync_v1_client_open,
            client_free: mysync_v1_client_free,
            host_open: mysync_v1_folder_host_open,
            host_next: mysync_v1_folder_host_next,
            host_reply: mysync_v1_folder_host_reply,
            host_free: mysync_v1_folder_host_free,
            frame_header: mysync_v1_folder_frame_header,
            frame_raw: mysync_v1_folder_frame_raw,
            frame_free: mysync_v1_folder_frame_free,
        };
        Ok(api)
    }
    pub(super) fn client(&self) -> Result<Client<'_>> {
        let mut ptr = ptr::null_mut();
        let mut id = Identity {
            account: [0; 64],
            device: [0; 64],
        };
        let status = unsafe { (self.client_open)(ptr::null_mut(), &mut ptr, &mut id) };
        if status != 0 {
            return Err(status_error(HostStage::OpenClient, status, None));
        }
        let ptr = NonNull::new(ptr).ok_or_else(|| failure("Open MySync client: success without client handle"))?;
        let client = Client {
            api: self,
            ptr,
            identity: id,
        };
        if !hex64(client.account()?) || !hex64(std::str::from_utf8(&client.identity.device)?) {
            return Err(failure("MySync original account identity invalid"));
        }
        Ok(client)
    }
}
pub(super) struct Client<'a> {
    api: &'a Api,
    ptr: NonNull<c_void>,
    identity: Identity,
}
impl Client<'_> {
    pub(super) fn account(&self) -> Result<&str> {
        Ok(std::str::from_utf8(&self.identity.account)?)
    }
    pub(super) fn host(&self) -> Result<Host<'_>> {
        let mut host = ptr::null_mut();
        let mut error = ptr::null_mut();
        let status = unsafe {
            (self.api.host_open)(self.ptr.as_ptr(), ptr::null_mut(), &mut host, &mut error)
        };
        let frame = Frame::from(self.api, error);
        if status != 0 {
            return Err(status_error(HostStage::ClaimHost, status, frame.as_ref()));
        }
        Ok(Host {
            client: self,
            ptr: NonNull::new(host).ok_or_else(|| failure("Claim linked-device host: success without host handle"))?,
        })
    }
}
impl Drop for Client<'_> {
    fn drop(&mut self) {
        unsafe { (self.api.client_free)(self.ptr.as_ptr()) }
    }
}
pub(super) struct Host<'a> {
    client: &'a Client<'a>,
    ptr: NonNull<c_void>,
}
impl Host<'_> {
    pub(super) fn next(&self) -> Result<Frame<'_>> {
        let mut frame = ptr::null_mut();
        let status =
            unsafe { (self.client.api.host_next)(self.ptr.as_ptr(), ptr::null_mut(), &mut frame) };
        let frame = Frame::from(self.client.api, frame);
        if status != 0 {
            return Err(status_error(HostStage::ReceiveRequest, status, frame.as_ref()));
        }
        frame.ok_or_else(|| failure("Receive original linked-device request: success without request frame"))
    }
    pub(super) fn reply(&self, id: u64, metadata: &[u8], raw: &[u8]) -> Result<bool> {
        let mut frame = ptr::null_mut();
        let status = unsafe {
            (self.client.api.host_reply)(
                self.ptr.as_ptr(),
                ptr::null_mut(),
                id,
                Slice::borrow(metadata),
                Slice::borrow(raw),
                &mut frame,
            )
        };
        let frame = Frame::from(self.client.api, frame);
        if status == 0 {
            return Ok(true);
        }
        // Native original host filesystem work may have happened. A valid
        // terminal settlement-unknown permits an independent next request
        // on the same retained live host, never retry this operation.
        if status == 3
            && frame
                .as_ref()
                .and_then(|f| f.metadata().ok())
                .is_some_and(|v| {
                    v["kind"] == "settled" && v["request_id"] == id && v["state"] == "unknown"
                })
        {
            eprintln!(
                "MyFM linked request settlement: {}",
                status_error(HostStage::ReplySettlement, status, frame.as_ref())
            );
            return Ok(false);
        }
        Err(status_error(HostStage::ReplySettlement, status, frame.as_ref()))
    }
}
impl Drop for Host<'_> {
    fn drop(&mut self) {
        unsafe { (self.client.api.host_free)(self.ptr.as_ptr()) }
    }
}
pub(super) struct Frame<'a> {
    api: &'a Api,
    ptr: NonNull<c_void>,
}
impl<'a> Frame<'a> {
    fn from(api: &'a Api, ptr: *mut c_void) -> Option<Self> {
        NonNull::new(ptr).map(|ptr| Self { api, ptr })
    }
    fn view(&self, method: View, field: &'static str, max: usize) -> Result<&[u8]> {
        let value = unsafe { method(self.ptr.as_ptr()) };
        validate_view(field, value, max)?;
        if value.len == 0 {
            return Ok(&[]);
        }
        // The library owns this one allocation for exactly this Frame.
        Ok(unsafe { std::slice::from_raw_parts(value.data, value.len) })
    }
    pub(super) fn metadata(&self) -> Result<Value> {
        let bytes = self.view(self.api.frame_header, "metadata", 600000)?;
        serde_json::from_slice(bytes).map_err(json_frame_error)
    }
    pub(super) fn raw(&self) -> Result<&[u8]> {
        self.view(self.api.frame_raw, "raw request", 262144)
    }
}
impl Drop for Frame<'_> {
    fn drop(&mut self) {
        unsafe { (self.api.frame_free)(self.ptr.as_ptr()) }
    }
}
// These checks never inspect invalid pointers or include input bytes in a
// diagnostic. Numeric lengths, fixed field labels and parser position only.
fn validate_view(field: &'static str, value: Slice, max: usize) -> Result<()> {
    if value.len > max {
        return Err(failure(format!("MySync {field} length {} exceeds {} byte limit", value.len, max)));
    }
    if value.len != 0 && value.data.is_null() {
        return Err(failure(format!("MySync {field} has null data with length {}", value.len)));
    }
    Ok(())
}
fn json_frame_error(error: serde_json::Error) -> Box<dyn std::error::Error> {
    use serde_json::error::Category;
    let category = match error.classify() {
        Category::Io => "I/O",
        Category::Syntax => "syntax",
        Category::Data => "data",
        Category::Eof => "unexpected end",
    };
    failure(format!("MySync metadata JSON {category} error at line {}, column {}", error.line(), error.column()))
}
// Host operation stages are fixed local labels. Never print an opaque request,
// peer/owner identity, raw frame, grant/path, or arbitrary provider text in
// the user service journal. Preserve exact known provider diagnostics.
#[derive(Clone, Copy)]
enum HostStage {
    OpenClient,
    ClaimHost,
    ReceiveRequest,
    ReplySettlement,
}
impl HostStage {
    fn label(self) -> &'static str {
        match self {
            Self::OpenClient => "Open MySync client",
            Self::ClaimHost => "Claim linked-device host",
            Self::ReceiveRequest => "Receive original linked-device request",
            Self::ReplySettlement => "Settle original linked-device reply",
        }
    }
}
fn known_provider_reason(reason: &str) -> bool {
    matches!(
        reason,
        "Original linked-folder host already connected"
            | "Original folder account/device changed"
            | "Original folder provider stopping"
            | "Original folder provider generation changed"
            | "Original folder application registration absent"
            | "Original folder registration unavailable"
            | "Original folder application registration changed"
            | "Original folder application registration revision changed"
            | "Original folder application binding invalid"
            | "Original folder application binding changed"
            | "Original folder application retired"
            | "Original folder retirement monitor unavailable"
            | "Original folder session generation or grant changed"
            | "Original folder session disappeared"
            | "Original folder session route changed"
            | "Original folder session route unavailable"
            | "Original folder session target changed"
            | "Original folder session context changed"
            | "Original folder transport changed"
            | "Original folder request timed out"
            | "Original folder response session closed"
            | "Original linked-folder operation timed out; outcome unobserved"
            | "Original linked-folder session acceptance timed out"
    )
}
fn status_message(stage: HostStage, status: Status, provider_reason: Option<&str>) -> String {
    let reason = match status {
        1 => "Original linked-device resource absent",
        2 => "Original linked-device request refused",
        3 => match stage {
            HostStage::OpenClient => "Original client-open outcome unobserved",
            HostStage::ClaimHost => "Original host-claim outcome unobserved",
            HostStage::ReceiveRequest => "Original request reception unobserved",
            HostStage::ReplySettlement => "Original linked-device operation outcome unobserved",
        },
        4 => "MySync provider unavailable",
        5 => "Invalid linked-device request",
        6 => "Original linked-device request cancelled",
        7 => "Original MySync account changed",
        8 => "Original linked-device host already owned",
        9 => "MySync internal linked-device failure",
        _ => "MySync native linked-device failure",
    };
    let mut message = format!("{}: {} (MySync status {})", stage.label(), reason, status);
    if let Some(detail) = provider_reason {
        if known_provider_reason(detail) {
            message.push_str(": ");
            message.push_str(detail);
        } else {
            message.push_str("; provider detail omitted");
        }
    }
    message
}
fn status_error(stage: HostStage, status: Status, frame: Option<&Frame<'_>>) -> Box<dyn std::error::Error> {
    match frame.map(Frame::metadata) {
        Some(Err(error)) => failure(format!("{}; provider error frame: {error}", status_message(stage, status, None))),
        metadata => {
            let reason = metadata.as_ref().and_then(|v| v.as_ref().ok()).and_then(|v| v["error"].as_str());
            failure(status_message(stage, status, reason))
        }
    }
}
#[cfg(test)]
mod status_tests {
    use super::*;

    #[test]
    fn linked_host_bounds_and_json_errors_are_exact_without_data() {
        let null = Slice { data: ptr::null(), len: 17 };
        assert_eq!(validate_view("metadata", null, 600000).unwrap_err().to_string(),
            "MySync metadata has null data with length 17");
        let oversized = Slice { data: ptr::null(), len: 262145 };
        assert_eq!(validate_view("raw request", oversized, 262144).unwrap_err().to_string(),
            "MySync raw request length 262145 exceeds 262144 byte limit");
        assert!(validate_view("raw request", Slice { data: ptr::null(), len: 0 }, 262144).is_ok());
        let error = serde_json::from_slice::<Value>(b"{!secret").unwrap_err();
        assert_eq!(json_frame_error(error).to_string(), "MySync metadata JSON syntax error at line 1, column 2");
        let error = serde_json::from_slice::<Value>(b"{").unwrap_err();
        assert_eq!(json_frame_error(error).to_string(), "MySync metadata JSON unexpected end error at line 1, column 1");
    }
    #[test]
    fn linked_host_unknown_identifies_actual_ffi_stage() {
        for (stage, label, reason) in [
            (HostStage::OpenClient, "Open MySync client", "Original client-open outcome unobserved"),
            (HostStage::ClaimHost, "Claim linked-device host", "Original host-claim outcome unobserved"),
            (HostStage::ReceiveRequest, "Receive original linked-device request", "Original request reception unobserved"),
            (HostStage::ReplySettlement, "Settle original linked-device reply", "Original linked-device operation outcome unobserved"),
        ] {
            assert_eq!(
                status_message(stage, 3, None),
                format!("{label}: {reason} (MySync status 3)")
            );
        }
    }
    #[test]
    fn linked_host_known_reason_is_exact_and_opaque_data_not_logged() {
        assert_eq!(
            status_message(HostStage::ClaimHost, 2, Some("Original folder application registration revision changed")),
            "Claim linked-device host: Original linked-device request refused (MySync status 2): Original folder application registration revision changed"
        );
        for detail in ["/private/file", "secret123", "Original folder application retired: secret123", "line\nbreak", &"a".repeat(64)] {
            let message = status_message(HostStage::ReplySettlement, 3, Some(detail));
            assert_eq!(message, "Settle original linked-device reply: Original linked-device operation outcome unobserved (MySync status 3); provider detail omitted");
            assert!(!message.contains(detail));
        }
    }
}
