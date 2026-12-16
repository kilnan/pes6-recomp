// Headless. From recomp/app run
// xcrun swiftc -parse-as-library -D PANEL_TESTS config_panel.swift tests/presets.swift -o /tmp/preset-tests
// /tmp/preset-tests turbo.txt
import Foundation

@main
struct PresetTests {
    static func main() throws {
        let fm = FileManager.default
        let root = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try fm.createDirectory(at: root, withIntermediateDirectories: false)
        defer { try? fm.removeItem(at: root) }
        let url = root.appendingPathComponent("settings.txt")
        let profile = SettingsFile(url: URL(fileURLWithPath: CommandLine.arguments[1]))
        let store = PresetStore(settings: url)
        let original = "# keep this\nPES6_HZ=50\nPES6_LOCAL=old\nPS2X_AUDIO_VOLUME=0.7\n"
        try original.write(to: url, atomically: true, encoding: .utf8)
        let model = Model(file: SettingsFile(url: url), profile: profile)
        precondition(model.names.isEmpty && model.selected.isEmpty)
        precondition(model.extra["PS2X_AUDIO_VOLUME"]?.value == "0.7")
        precondition(turboSettings.count == 8 && profile.value("PES6_HZ_DEFAULT") == "60")
        for s in turboSettings {
            precondition(model.values[s.key] == "" && profile.value(s.key) == s.choices[1].value)
        }

        let name = "Città 2 · 60 Hz"
        let input = profile.lines + [
            "PES6_HZ=60", "PES6_HZ=50", "PES6_CONFIG_PANEL=0", "PS2X_MC_ROOT=/private/a=b c",
            "PES6_REWRITE_BAD-NAME=1", "PATH=/bad", "PES6_lower=0", "# PES6_LOCAL=ignored"
        ]
        try store.write(input.joined(separator: "\r\n"), named: name, replace: false)
        try model.select(name)
        precondition(model.values["PES6_HZ"] == "60" && model.dontAsk && model.extra.isEmpty)
        for s in turboSettings {
            precondition(model.values[s.key] == profile.value(s.key))
            model.values[s.key] = "0"
        }
        try model.savePreset("Edited")
        let unchanged = try String(contentsOf: url, encoding: .utf8)
        precondition(unchanged == original)
        let copy = try store.read("Edited")
        precondition(copy.lines.allSatisfy { SettingsFile.key($0) != nil })
        precondition(copy.value("PS2X_MC_ROOT") == "/private/a=b c" && copy.value("PES6_LOCAL") == nil)
        precondition(turboSettings.allSatisfy { copy.value($0.key) == "0" })
        try model.select("")
        precondition(model.values["PES6_HZ"] == "50" && !model.dontAsk)
        try model.select("Edited")
        model.values["PES6_HZ"] = "auto"
        try model.saveSettings()
        let saved = SettingsFile(url: url)
        precondition(saved.lines.contains("# keep this") && saved.value("PES6_LOCAL") == nil)
        let next = Model(file: saved)
        precondition(next.selected == "Edited" && next.values["PES6_HZ"] == "auto" && next.dontAsk)
        try next.select(next.selected)
        precondition(next.values["PES6_HZ"] == "60")
        do {
            try next.savePreset(name)
            fatalError("Replaced a preset without confirmation")
        } catch CocoaError.fileWriteFileExists {}
        try next.savePreset(name, replace: true)
        try next.deletePreset()
        precondition(next.selected.isEmpty && next.names == ["Edited"])
        try store.delete("Edited")
        precondition(Model(file: saved).selected.isEmpty)

        for bad in ["", "../other", "x/y", ".hidden", "a\nb", " a", String(repeating: "a", count: 252)] {
            precondition(!PresetStore.valid(bad))
        }
        try fm.createSymbolicLink(at: store.directory.appendingPathComponent("Link.txt"), withDestinationURL: url)
        let listed = try store.names()
        precondition(listed.isEmpty)
        do {
            try next.select("Link")
            fatalError("Followed a symlink")
        } catch {}
        print("Preset tests passed")
    }
}
