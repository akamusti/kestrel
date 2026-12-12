//! Throwaway `QAbstractListModel` subclass written in Rust (Phase 1 spike).
//!
//! Proves the exact mechanics `SearchModel` will need in Phase 6:
//! `#[base = QAbstractListModel]`, `data`/`roleNames`/`rowCount` overrides,
//! `beginInsertRows`/`endInsertRows`, `beginRemoveRows`/`endRemoveRows`,
//! `dataChanged` with roles, and a worker-thread insert marshalled back via
//! `qt_thread().queue(...)`. This file is a proof, not production code —
//! `SearchModel` gets its own model in Phase 6.

#[cxx_qt::bridge]
pub mod qobject {
    #[namespace = ""]
    unsafe extern "C++Qt" {
        include!(<QtCore/QAbstractListModel>);
        #[qobject]
        type QAbstractListModel;
    }

    #[namespace = ""]
    unsafe extern "C++" {
        include!("cxx-qt-lib/qbytearray.h");
        type QByteArray = cxx_qt_lib::QByteArray;

        include!("cxx-qt-lib/qhash.h");
        type QHash_i32_QByteArray = cxx_qt_lib::QHash<cxx_qt_lib::QHashPair_i32_QByteArray>;

        include!("cxx-qt-lib/qmodelindex.h");
        type QModelIndex = cxx_qt_lib::QModelIndex;

        include!("cxx-qt-lib/qstring.h");
        type QString = cxx_qt_lib::QString;

        include!("cxx-qt-lib/qvariant.h");
        type QVariant = cxx_qt_lib::QVariant;

        include!("cxx-qt-lib/qvector.h");
        type QVector_i32 = cxx_qt_lib::QVector<i32>;
    }

    #[qenum(SpikeListModel)]
    pub enum Roles {
        Id,
        Name,
    }

    extern "RustQt" {
        #[qobject]
        #[base = QAbstractListModel]
        #[qml_element]
        #[qproperty(i32, count)]
        type SpikeListModel = super::SpikeListModelRust;
    }

    impl cxx_qt::Threading for SpikeListModel {}

    unsafe extern "RustQt" {
        #[inherit]
        #[qsignal]
        #[cxx_name = "dataChanged"]
        fn data_changed(
            self: Pin<&mut SpikeListModel>,
            top_left: &QModelIndex,
            bottom_right: &QModelIndex,
            roles: &QVector_i32,
        );

        /// Safety: caller must pair with `end_insert_rows`.
        #[inherit]
        #[cxx_name = "beginInsertRows"]
        unsafe fn begin_insert_rows(
            self: Pin<&mut SpikeListModel>,
            parent: &QModelIndex,
            first: i32,
            last: i32,
        );

        /// Safety: caller must pair with `begin_insert_rows`.
        #[inherit]
        #[cxx_name = "endInsertRows"]
        unsafe fn end_insert_rows(self: Pin<&mut SpikeListModel>);

        /// Safety: caller must pair with `end_remove_rows`.
        #[inherit]
        #[cxx_name = "beginRemoveRows"]
        unsafe fn begin_remove_rows(
            self: Pin<&mut SpikeListModel>,
            parent: &QModelIndex,
            first: i32,
            last: i32,
        );

        /// Safety: caller must pair with `begin_remove_rows`.
        #[inherit]
        #[cxx_name = "endRemoveRows"]
        unsafe fn end_remove_rows(self: Pin<&mut SpikeListModel>);

        #[inherit]
        fn index(self: &SpikeListModel, row: i32, column: i32, parent: &QModelIndex)
            -> QModelIndex;
    }

    extern "RustQt" {
        #[qinvokable]
        #[cxx_name = "appendItem"]
        fn append_item(self: Pin<&mut SpikeListModel>, name: &QString);

        #[qinvokable]
        #[cxx_name = "appendOnThread"]
        fn append_on_thread(self: Pin<&mut SpikeListModel>, name: QString);

        #[qinvokable]
        #[cxx_name = "removeAt"]
        fn remove_at(self: Pin<&mut SpikeListModel>, row: i32);

        #[qinvokable]
        #[cxx_name = "updateFirst"]
        fn update_first(self: Pin<&mut SpikeListModel>, name: &QString);

        #[qinvokable]
        #[cxx_override]
        #[cxx_name = "data"]
        fn data(self: &SpikeListModel, index: &QModelIndex, role: i32) -> QVariant;

        #[qinvokable]
        #[cxx_override]
        #[cxx_name = "roleNames"]
        fn role_names(self: &SpikeListModel) -> QHash_i32_QByteArray;

        #[qinvokable]
        #[cxx_override]
        #[cxx_name = "rowCount"]
        fn row_count(self: &SpikeListModel, parent: &QModelIndex) -> i32;
    }
}

use core::pin::Pin;
use cxx_qt::{CxxQtType, Threading};
use cxx_qt_lib::{
    QByteArray, QHash, QHashPair_i32_QByteArray, QModelIndex, QString, QVariant, QVector,
};

#[derive(Default)]
pub struct SpikeListModelRust {
    count: i32,
    items: Vec<(u32, QString)>,
    next_id: u32,
}

impl qobject::SpikeListModel {
    pub fn append_item(mut self: Pin<&mut Self>, name: &QString) {
        let row = self.items.len() as i32;
        let id = self.next_id;
        unsafe {
            self.as_mut()
                .begin_insert_rows(&QModelIndex::default(), row, row);
            self.as_mut().rust_mut().next_id += 1;
            self.as_mut().rust_mut().items.push((id, name.clone()));
            self.as_mut().end_insert_rows();
        }
        let count = self.items.len() as i32;
        self.set_count(count);
    }

    pub fn append_on_thread(self: Pin<&mut Self>, name: QString) {
        let qt_thread = self.qt_thread();
        std::thread::spawn(move || {
            let _ = qt_thread.queue(move |mut this| {
                this.as_mut().append_item(&name);
            });
        });
    }

    pub fn remove_at(mut self: Pin<&mut Self>, row: i32) {
        if row < 0 || (row as usize) >= self.items.len() {
            return;
        }
        unsafe {
            self.as_mut()
                .begin_remove_rows(&QModelIndex::default(), row, row);
            self.as_mut().rust_mut().items.remove(row as usize);
            self.as_mut().end_remove_rows();
        }
        let count = self.items.len() as i32;
        self.set_count(count);
    }

    pub fn update_first(mut self: Pin<&mut Self>, name: &QString) {
        if self.items.is_empty() {
            return;
        }
        self.as_mut().rust_mut().items[0].1 = name.clone();
        let index = self.index(0, 0, &QModelIndex::default());
        let mut roles = QVector::<i32>::default();
        roles.append(qobject::Roles::Name.repr);
        self.as_mut().data_changed(&index, &index, &roles);
    }

    pub fn data(&self, index: &QModelIndex, role: i32) -> QVariant {
        let Some((id, name)) = self.items.get(index.row() as usize) else {
            return QVariant::default();
        };
        let role = qobject::Roles { repr: role };
        match role {
            qobject::Roles::Id => QVariant::from(id),
            qobject::Roles::Name => QVariant::from(name),
            _ => QVariant::default(),
        }
    }

    pub fn role_names(&self) -> QHash<QHashPair_i32_QByteArray> {
        let mut roles = QHash::<QHashPair_i32_QByteArray>::default();
        roles.insert(qobject::Roles::Id.repr, QByteArray::from("id"));
        roles.insert(qobject::Roles::Name.repr, QByteArray::from("name"));
        roles
    }

    pub fn row_count(&self, _parent: &QModelIndex) -> i32 {
        self.items.len() as i32
    }
}
