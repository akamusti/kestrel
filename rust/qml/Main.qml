import QtQuick
import QtQuick.Controls
import QtQuick.Window
import Kestrel.Spike

// Phase 1 spike driver: exercises the Rust-backed types the way production
// QML would, then reports through the `passed`/`failed` root properties.
// The C++ harness polls those and maps them to the process exit code.
Window {
    id: root
    width: 400
    height: 300
    visible: true

    property bool passed: false
    property bool failed: false
    property string failureReason: ""
    property var seenNames: []

    function fail(reason) {
        if (!root.failed) {
            root.failed = true;
            root.failureReason = reason;
            console.log("SPIKE FAIL: " + reason);
        }
    }

    function succeed() {
        if (!root.failed && !root.passed) {
            root.passed = true;
            console.log("SPIKE PASS");
        }
    }

    SpikeGreeter {
        id: greeter
    }

    SpikeListModel {
        id: listModel
    }

    ListView {
        id: list
        anchors.fill: parent
        model: listModel

        delegate: Item {
            required property string name
            Component.onCompleted: root.seenNames.push(name)
            onNameChanged: root.seenNames.push(name)
        }
    }

    Connections {
        target: greeter

        function onWorkerUpdated(message) {
            if (message.toString().indexOf("worker:") === 0) {
                if (greeter.updates !== 1)
                    root.fail("greeter.updates expected 1, got " + greeter.updates);
                else if (greeter.message.toString().indexOf("worker:") !== 0)
                    root.fail("greeter.message not updated from worker thread");
                else if (root.seenNames.indexOf("ALPHA") === -1)
                    root.fail("dataChanged did not reach the ListView delegate; seen=["
                              + root.seenNames.join(",") + "] count=" + list.count);
                else
                    greeter.probeDbus();
            } else if (message.toString().indexOf("zbus") === 0) {
                if (message.toString().indexOf("ok:") === -1)
                    root.fail("zbus probe failed: " + message);
                else
                    root.succeed();
            }
        }
    }

    Component.onCompleted: {
        // 1. Invokable returning a value.
        var greeting = greeter.greet("Kestrel");
        if (greeting !== "Hello, Kestrel!")
            root.fail("greet() returned: " + greeting);

        // 2. Direct inserts + dataChanged with roles.
        listModel.appendItem("alpha");
        listModel.appendItem("beta");
        listModel.updateFirst("ALPHA");
        if (listModel.count !== 2)
            root.fail("listModel.count expected 2, got " + listModel.count);

        // 3. Worker-thread insert (queued back onto the Qt thread).
        listModel.appendOnThread("gamma");

        // 4. Remove notifications.
        listModel.removeAt(1);

        // 5. Background property + signal round-trip, then zbus probe.
        greeter.requestWorkerUpdate();
    }
}
