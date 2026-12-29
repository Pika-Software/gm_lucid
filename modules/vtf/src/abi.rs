//! The C ABI used from JavaScript: allocate an input buffer, write the image bytes and the JSON options
//! into it, call `tc_convert`, then read `tc_output_ptr` / `tc_output_len` (the image, or the error message).

use std::cell::RefCell;

thread_local! {
    static OUTPUT: RefCell<Vec<u8>> = const { RefCell::new(Vec::new()) };
}

#[unsafe(no_mangle)]
pub extern "C" fn tc_alloc(len: usize) -> *mut u8 {
    let mut buffer = std::mem::ManuallyDrop::new(Vec::<u8>::with_capacity(len.max(1)));
    buffer.as_mut_ptr()
}

/// # Safety
/// `ptr` / `len` must come from `tc_alloc`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn tc_free(ptr: *mut u8, len: usize) {
    drop(unsafe { Vec::from_raw_parts(ptr, 0, len.max(1)) });
}

/// Returns 0 on success (output = image bytes), 1 on failure (output = UTF-8 error message).
///
/// # Safety
/// Both ranges must be readable memory written by the caller.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn tc_convert(input: *const u8, input_len: usize, options: *const u8, options_len: usize) -> u32 {
    let input = unsafe { std::slice::from_raw_parts(input, input_len) };
    let options = unsafe { std::slice::from_raw_parts(options, options_len) };
    let result = serde_json::from_slice::<crate::Options>(options)
        .map_err(|e| format!("invalid options: {e}"))
        .and_then(|options| crate::convert(input, &options));
    let (status, bytes) = match result {
        Ok(bytes) => (0, bytes),
        Err(message) => (1, message.into_bytes()),
    };
    OUTPUT.with_borrow_mut(|output| *output = bytes);
    status
}

#[unsafe(no_mangle)]
pub extern "C" fn tc_output_ptr() -> *const u8 {
    OUTPUT.with_borrow(|output| output.as_ptr())
}

#[unsafe(no_mangle)]
pub extern "C" fn tc_output_len() -> usize {
    OUTPUT.with_borrow(|output| output.len())
}

#[unsafe(no_mangle)]
pub extern "C" fn tc_output_free() {
    OUTPUT.with_borrow_mut(|output| *output = Vec::new());
}
