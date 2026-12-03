//! Per-host rate limiter: at most `permits` requests in any `period_ms` window.

use alloc::collections::{BTreeMap, VecDeque};
use alloc::string::String;
use core::sync::atomic::{AtomicU32, Ordering};

use crate::host;
use crate::sync::Mutex;

#[derive(Clone, Copy)]
pub struct Rate {
    pub permits: u32,
    pub period_ms: u32,
}

static WINDOWS: Mutex<BTreeMap<String, VecDeque<u64>>> = Mutex::new(BTreeMap::new());

/// Shrinks every period (percent); tests use it to keep rate-limited flows fast.
static SCALE_PCT: AtomicU32 = AtomicU32::new(100);

#[allow(dead_code)]
pub fn set_scale_pct(pct: u32) {
    SCALE_PCT.store(pct.max(1), Ordering::SeqCst);
}

/// Blocks until a request to `host` may be sent. Returns the milliseconds waited.
pub fn acquire(host_key: &str, rate: Rate) -> u64 {
    let period = (rate.period_ms as u64 * SCALE_PCT.load(Ordering::SeqCst) as u64 / 100).max(1);
    let permits = rate.permits.max(1) as usize;
    let start = host::now_ms();
    loop {
        let wait = {
            let mut m = WINDOWS.lock();
            let q = m.entry(String::from(host_key)).or_default();
            let now = host::now_ms();
            while let Some(&t) = q.front() {
                if now >= t + period {
                    q.pop_front();
                } else {
                    break;
                }
            }
            if q.len() < permits {
                q.push_back(now);
                0
            } else {
                (q[0] + period).saturating_sub(now).max(1)
            }
        };
        if wait == 0 {
            return host::now_ms() - start;
        }
        host::sleep_ms(wait as u32);
    }
}
