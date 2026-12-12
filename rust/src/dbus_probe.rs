//! zbus spike: one harmless read-only session-bus call.
//!
//! `ListNames` on `org.freedesktop.DBus` mutates nothing and needs no service
//! to be running. The call runs on a plain worker thread with a minimal
//! `futures` executor; results are handed back to the Qt thread by the
//! caller through CXX-Qt's `qt_thread().queue(...)`. No tokio runtime is
//! pulled in for the spike — if Phase 5 needs one, that is a separate,
//! justified dependency decision.

/// Number of names currently registered on the session bus.
pub async fn list_session_names() -> Result<usize, String> {
    let connection = zbus::Connection::session()
        .await
        .map_err(|e| format!("session bus connect failed: {e}"))?;
    let reply = connection
        .call_method(
            Some("org.freedesktop.DBus"),
            "/org/freedesktop/DBus",
            Some("org.freedesktop.DBus"),
            "ListNames",
            &(),
        )
        .await
        .map_err(|e| format!("ListNames call failed: {e}"))?;
    let names: Vec<String> = reply
        .body()
        .deserialize()
        .map_err(|e| format!("ListNames reply decode failed: {e}"))?;
    Ok(names.len())
}

/// Blocking entry point for a worker thread: drives the async probe to
/// completion without ever touching the Qt thread.
pub fn list_session_names_blocking() -> Result<usize, String> {
    futures::executor::block_on(list_session_names())
}

#[cfg(test)]
mod tests {
    use super::list_session_names_blocking;

    #[test]
    fn session_bus_answers_list_names() {
        // Set DBUS_SESSION_BUS_ADDRESS in the environment to run this;
        // without a session bus it is skipped rather than failed.
        if std::env::var_os("DBUS_SESSION_BUS_ADDRESS").is_none() {
            eprintln!("skipping: no session bus in this environment");
            return;
        }
        let count = list_session_names_blocking().expect("ListNames should succeed");
        assert!(count > 0, "a live session bus always lists at least itself");
    }
}
