use cxx_qt_build::{CxxQtBuilder, QmlModule};

fn main() {
    CxxQtBuilder::new_qml_module(QmlModule::new("Kestrel.Spike").qml_file("qml/Main.qml"))
        .qt_module("Qml")
        .files(["src/greeter.rs", "src/list_model.rs"])
        .build();
}
