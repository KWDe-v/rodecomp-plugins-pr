//! Mouse-move throttling for the window's event loop (Windows).
//!
//! egui-winit repaints the whole window for every `CursorMoved`, and winit turns each `WM_MOUSEMOVE` into one, so the
//! frame rate followed the mouse's report rate, capped only by vsync, which Wine often does not honour. The hook lets
//! one move through per [`INTERVAL`]; a move that comes sooner is held and delivered when the interval is over (by a
//! window timer), so the last position always arrives. A held move is delivered first when another mouse message
//! (button, wheel) comes, so egui sees the pointer where the click happened.

use std::time::{Duration, Instant};

use windows_sys::Win32::UI::WindowsAndMessaging::{
    DispatchMessageW, KillTimer, MSG, PostMessageW, SetTimer, WM_MOUSEFIRST, WM_MOUSELAST, WM_MOUSEMOVE, WM_TIMER,
};
use winit::platform::windows::EventLoopBuilderExtWindows;

/// The shortest time between two delivered moves: about 60 per second.
const INTERVAL: Duration = Duration::from_millis(16);
/// The window timer that delivers a held move; any id the window doesn't use itself.
const TIMER_ID: usize = 0x524f_504d;

pub fn install(builder: &mut eframe::EventLoopBuilder<eframe::UserEvent>) {
    let mut last: Option<Instant> = None;
    let mut held: Option<MSG> = None;
    builder.with_msg_hook(move |msg| {
        // SAFETY: winit passes the MSG it just took off the queue, valid for the duration of the call.
        let msg = unsafe { &*msg.cast::<MSG>() };
        match msg.message {
            WM_TIMER if msg.wParam == TIMER_ID => {
                // SAFETY: the timer was set on this window by the code below.
                unsafe { KillTimer(msg.hwnd, TIMER_ID) };
                if let Some(held) = held.take() {
                    // Back through the queue (and this hook): the interval is over, so it is delivered.
                    // SAFETY: plain message post to a window of this thread.
                    unsafe { PostMessageW(held.hwnd, WM_MOUSEMOVE, held.wParam, held.lParam) };
                }
                true
            }
            WM_MOUSEMOVE => {
                let now = Instant::now();
                let wait = last.map_or(Duration::ZERO, |last| INTERVAL.saturating_sub(now - last));
                if wait.is_zero() {
                    last = Some(now);
                    if held.take().is_some() {
                        // SAFETY: as above.
                        unsafe { KillTimer(msg.hwnd, TIMER_ID) };
                    }
                    return false;
                }
                if held.replace(*msg).is_none() {
                    // SAFETY: a timer on this thread's window, without a callback: WM_TIMER comes back through the hook.
                    unsafe { SetTimer(msg.hwnd, TIMER_ID, wait.as_millis().max(1) as u32, None) };
                }
                true
            }
            // Every other mouse message (WM_MOUSEMOVE is WM_MOUSEFIRST and is handled above).
            message if (WM_MOUSEFIRST + 1..=WM_MOUSELAST).contains(&message) => {
                if let Some(held) = held.take() {
                    // SAFETY: as above; the held move goes to the window procedure before this button or wheel.
                    unsafe {
                        KillTimer(held.hwnd, TIMER_ID);
                        DispatchMessageW(&held);
                    }
                    last = Some(Instant::now());
                }
                false
            }
            _ => false,
        }
    });
}
