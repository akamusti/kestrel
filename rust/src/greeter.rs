//! Minimal Rust-backed QObject for the Phase 1 spike.
//!
//! Proves, from QML: property read/write + notify, an invokable returning a
//! value, a custom signal, a background-thread update marshalled back with
//! `qt_thread().queue(...)`, and a zbus probe executed off the Qt thread.

#[cxx_qt::bridge]
pub mod qobject {
    #[namespace = ""]
    unsafe extern "C++" {
        include!("cxx-qt-lib/qstring.h");
        type QString = cxx_qt_lib::QString;
    }

    extern "RustQt" {
        #[qobject]
        #[qml_element]
        #[qproperty(QString, message)]
        #[qproperty(i32, updates)]
        #[qproperty(QString, dbus_result)]
        type SpikeGreeter = super::SpikeGreeterRust;

        #[qinvokable]
        #[cxx_name = "greet"]
        fn greet(self: &SpikeGreeter, name: &QString) -> QString;

        /// Spawn a worker thread that queues a message update back onto
        /// the Qt thread after a short delay.
        #[qinvokable]
        #[cxx_name = "requestWorkerUpdate"]
        fn request_worker_update(self: Pin<&mut SpikeGreeter>);

        /// Run the zbus ListNames probe on a worker thread.
        #[qinvokable]
        #[cxx_name = "probeDbus"]
        fn probe_dbus(self: Pin<&mut SpikeGreeter>);
    }

    extern "RustQt" {
        #[qsignal]
        #[cxx_name = "workerUpdated"]
        fn worker_updated(self: Pin<&mut SpikeGreeter>, message: &QString);
    }

    impl cxx_qt::Threading for SpikeGreeter {}
}

use core::pin::Pin;
use cxx_qt::Threading;
use cxx_qt_lib::QString;

#[derive(Default)]
pub struct SpikeGreeterRust {
    message: QString,
    updates: i32,
    dbus_result: QString,
}

impl qobject::SpikeGreeter {
    pub fn greet(&self, name: &QString) -> QString {
        QString::from(&format!("Hello, {}!", name.to_string()))
    }

    pub fn request_worker_update(self: Pin<&mut Self>) {
        let qt_thread = self.qt_thread();
        std::thread::spawn(move || {
            std::thread::sleep(std::time::Duration::from_millis(50));
            let _ = qt_thread.queue(|mut this| {
                let message = QString::from("worker: updated from background thread");
                this.as_mut().set_message(message.clone());
                let next = this.updates() + 1;
                this.as_mut().set_updates(next);
                this.as_mut().worker_updated(&message);
            });
        });
    }

    pub fn probe_dbus(self: Pin<&mut Self>) {
        let qt_thread = self.qt_thread();
        std::thread::spawn(move || {
            let result = match super::dbus_probe::list_session_names_blocking() {
                Ok(count) => format!("zbus ListNames ok: {count} names"),
                Err(error) => format!("zbus ListNames failed: {error}"),
            };
            let _ = qt_thread.queue(move |mut this| {
                this.as_mut().set_dbus_result(QString::from(&result));
                this.as_mut().worker_updated(&QString::from(&result));
            });
        });
    }
}
