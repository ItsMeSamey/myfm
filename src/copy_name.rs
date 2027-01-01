//! Exact shared local/remote same-entry copy naming policy.
//! Independent of filesystem effects; actual local atomic publication
//! and remote no-overwrite create both use this same planner.
use std::{ffi::{OsStr,OsString},os::unix::ffi::{OsStrExt,OsStringExt}};
pub(super) const MAX_COPIES:u32=100_000;

pub(super) struct CopyName<'a> {
    stem: &'a [u8],
    extension: &'a [u8],
    pub(super) first: u32,
    max_len: usize,
    valid_utf8: bool,
}
impl<'a> CopyName<'a> {
    pub(super) fn new(name: &'a OsStr, folder: bool, max_len: usize) -> Self {
        let bytes = name.as_bytes();
        // Keep conventional compound archive extensions together, and treat
        // a lone leading dot as part of a dotfile, not as an extension.
        const COMPOUND: &[&[u8]] = &[
            b".tar.gz",
            b".tar.bz2",
            b".tar.xz",
            b".tar.zst",
            b".tar.lz4",
            b".tar.lzma",
            b".tar.lz",
            b".tar.br",
            b".tar.z",
            b".cpio.gz",
            b".cpio.xz",
        ];
        let split = if folder {
            bytes.len()
        } else {
            COMPOUND
                .iter()
                .find_map(|ext| {
                    (bytes.len() > ext.len()
                        && bytes[bytes.len() - ext.len()..].eq_ignore_ascii_case(ext))
                    .then(|| bytes.len() - ext.len())
                })
                .or_else(|| {
                    bytes
                        .iter()
                        .rposition(|&b| b == b'.')
                        .filter(|&i| i > 0 && i + 1 < bytes.len())
                })
                .unwrap_or(bytes.len())
        };
        let (mut stem, extension) = bytes.split_at(split);
        let mut first = 1;
        // Copying a copy should continue the recognizable numbering rather
        // than accumulating "(copy) (copy)" tails.
        if let Some(base) = stem.strip_suffix(b" (copy)").filter(|s| !s.is_empty()) {
            stem = base;
            first = 2;
        } else if stem.ends_with(b")") {
            if let Some(at) = stem.windows(7).rposition(|w| w == b" (copy ") {
                if at > 0 {
                    let digit = &stem[at + 7..stem.len() - 1];
                    if let Ok(s) = std::str::from_utf8(digit) {
                        if let Ok(n) = s.parse::<u32>() {
                            if (2..MAX_COPIES).contains(&n) && !s.starts_with('0') {
                                stem = &stem[..at];
                                first = n + 1;
                            }
                        }
                    }
                }
            }
        }
        Self {
            stem,
            extension,
            first,
            max_len,
            valid_utf8: std::str::from_utf8(stem).is_ok(),
        }
    }
    // A copy number needs at most ten decimal digits. Keep its suffix on
    // the stack; the local result needs only its final allocation.
    fn parts(&self, n: u32) -> Result<(usize, [u8; 18], usize), String> {
        let mut suffix = [0u8; 18];
        let used = if n == 1 {
            suffix[..7].copy_from_slice(b" (copy)");
            7
        } else {
            let mut digits = [0u8; 10];
            let mut at = digits.len();
            let mut value = n;
            loop {
                at -= 1;
                digits[at] = b'0' + (value % 10) as u8;
                value /= 10;
                if value == 0 { break; }
            }
            let end = 7 + digits.len() - at;
            suffix[..7].copy_from_slice(b" (copy ");
            suffix[7..end].copy_from_slice(&digits[at..]);
            suffix[end] = b')';
            end + 1
        };
        let room = self
            .max_len
            .checked_sub(used + self.extension.len())
            .filter(|&n| n > 0)
            .ok_or("Filename extension is too long to add a copy suffix")?;
        let mut len = room.min(self.stem.len());
        if self.valid_utf8 {
            while len > 0 && len < self.stem.len() && self.stem[len] & 0b1100_0000 == 0b1000_0000 {
                len -= 1;
            }
        }
        if len == 0 {
            return Err("Filename is too long to add a copy suffix".into());
        }
        Ok((len, suffix, used))
    }
    pub(super) fn candidate(&self, n: u32) -> Result<OsString, String> {
        let (len, suffix, used) = self.parts(n)?;
        let mut raw = Vec::with_capacity(len + used + self.extension.len());
        raw.extend_from_slice(&self.stem[..len]);
        raw.extend_from_slice(&suffix[..used]);
        raw.extend_from_slice(self.extension);
        Ok(OsString::from_vec(raw))
    }
    fn candidate_into(&self, n: u32, out: &mut [u8]) -> Result<usize, String> {
        let (len, suffix, used) = self.parts(n)?;
        let end = len + used + self.extension.len();
        if end > out.len() { return Err("Filename is too long to add a copy suffix".into()); }
        out[..len].copy_from_slice(&self.stem[..len]);
        out[len..len + used].copy_from_slice(&suffix[..used]);
        out[len + used..end].copy_from_slice(self.extension);
        Ok(end)
    }
}

/// Shared same-entry duplicate naming for the GUI's explicit remote copy.
/// The actual planner above is also used for local atomic publication.
/// Caller-owned bounded buffer; no allocation or path authority crosses FFI.
/// ordinal=0 starts at the exact next recognizable copy number.
pub(crate) unsafe extern "C" fn copy_name_candidate(
    name:*const u8,len:usize,folder:u8,ordinal:u32,out:*mut u8,cap:usize
)->usize{
    if name.is_null()||out.is_null()||len==0||len>255||cap==0||cap>255||folder>1{return 0;}
    let bytes=unsafe{std::slice::from_raw_parts(name,len)};
    if bytes.contains(&0)||bytes.contains(&b'/'){return 0;}
    let names=CopyName::new(OsStr::from_bytes(bytes),folder!=0,cap);
    let Some(n)=names.first.checked_add(ordinal).filter(|&n|n<=MAX_COPIES) else{return 0};
    // Keep the prior overlap behavior: do not write the caller buffer
    // while the borrowed input name is still being used.
    let mut result = [0u8; 255];
    let Ok(len)=names.candidate_into(n, &mut result[..cap]) else{return 0};
    unsafe{std::ptr::copy_nonoverlapping(result.as_ptr(),out,len);}
    len
}

#[cfg(test)]
mod tests{
    use super::*;
    #[test]
    fn remote_copy_naming_ffi_uses_exact_local_planner() {
        for (name,folder,ordinal,expected) in [
            ("archive.tar.gz",0,0,"archive (copy).tar.gz"),
            ("archive (copy).tar.gz",0,0,"archive (copy 2).tar.gz"),
            ("archive (copy 2).tar.gz",0,0,"archive (copy 3).tar.gz"),
            ("folder.tar.gz",1,0,"folder.tar.gz (copy)"),
            ("é.txt",0,1,"é (copy 2).txt"),
        ] {
            let mut out=[0u8;255];
            let n=unsafe{copy_name_candidate(name.as_ptr(),name.len(),folder,ordinal,out.as_mut_ptr(),out.len())};
            assert_eq!(&out[..n],expected.as_bytes());
        }
        let mut out=[0u8;255];
        let name="é".repeat(124)+".txt";
        let n=unsafe{copy_name_candidate(name.as_ptr(),name.len(),0,0,out.as_mut_ptr(),out.len())};
        assert!(n<=255&&std::str::from_utf8(&out[..n]).unwrap().ends_with(" (copy).txt"));
        assert_eq!(unsafe{copy_name_candidate(b"a".as_ptr(),1,0,u32::MAX,out.as_mut_ptr(),out.len())},0);
    }
    #[test]
    fn local_and_remote_ordinals_identical_and_bounded(){
        for (name,folder) in [(".hidden",false),("a.tar.xz",false),("dir.tar.xz",true),("é.txt",false),("thing (copy 3)",false)] {
            let native=CopyName::new(OsStr::new(name),folder,255);
            for ordinal in 0..4{
                let expected=native.candidate(native.first+ordinal).unwrap();
                let mut out=[0u8;255];
                let n=unsafe{copy_name_candidate(name.as_ptr(),name.len(),u8::from(folder),ordinal,out.as_mut_ptr(),out.len())};
                assert_eq!(&out[..n],expected.as_bytes());
            }
        }
        let mut tiny=[0u8;6];
        assert_eq!(unsafe{copy_name_candidate(b"a".as_ptr(),1,0,0,tiny.as_mut_ptr(),tiny.len())},0);
    }
    #[test]
    fn stack_suffix_preserves_byte_boundaries_and_full_u32_decimal() {
        let utf8=CopyName::new(OsStr::new("é文.txt"),false,13);
        assert_eq!(utf8.candidate(1).unwrap().as_bytes(), "é (copy).txt".as_bytes());
        let invalid=CopyName::new(OsStr::from_bytes(b"\xffxyz.txt"),false,13);
        assert_eq!(invalid.candidate(1).unwrap().as_bytes(),b"\xffx (copy).txt");
        let name=CopyName::new(OsStr::new("file"),false,255);
        assert_eq!(name.candidate(0).unwrap().as_bytes(),b"file (copy 0)");
        assert_eq!(name.candidate(u32::MAX).unwrap().as_bytes(),b"file (copy 4294967295)");
    }
    #[test]
    fn bounded_ffi_preserves_overlapping_input_and_output() {
        let mut bytes=[0x5a;255];
        let source=b"archive.tar.gz";
        bytes[..source.len()].copy_from_slice(source);
        let n=unsafe{copy_name_candidate(bytes.as_ptr(),source.len(),0,0,bytes.as_mut_ptr().add(1),254)};
        assert_eq!(&bytes[1..n+1],b"archive (copy).tar.gz");
        assert!(bytes[n+1..].iter().all(|&b|b==0x5a));
    }
}
