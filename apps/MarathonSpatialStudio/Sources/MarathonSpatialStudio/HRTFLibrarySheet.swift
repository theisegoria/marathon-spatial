import StudioKit
import SwiftUI

/// Every HRTF set the studio can use, searchable, with its measurement and licence: the set in use, the one Find My HRTF chose,
/// and the way to run the test or import a SOFA file.
struct HRTFLibrarySheet: View {
    @Binding var render: RenderSettings
    var session: ProjectSession
    @Environment(\.dismiss) private var dismiss
    @State private var search = ""
    @State private var selection: String?

    /// The library default is listed as a row of its own, with this id.
    static let defaultRow = "library-default"

    private var rows: [HRTFSetInfo] {
        let all = [HRTFSetInfo(id: Self.defaultRow, name: "Library default", detail: "The set the library picks", licence: "As shipped")] + session.hrtfSets
        guard !search.isEmpty else { return all }
        return all.filter { "\($0.name) \($0.detail) \($0.licence)".localizedCaseInsensitiveContains(search) }
    }

    private var current: String { render.hrtfSet ?? Self.defaultRow }

    var body: some View {
        VStack(alignment: .leading, spacing: Theme.Space.oneHalf) {
            VStack(alignment: .leading, spacing: Theme.Space.hairline) {
                Text("HRTF Library").font(.title2.bold())
                Text("Each set is one person's (or a model head's) ears, measured. The one that suits your ears puts sounds behind and above you where they belong.")
                    .font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
            TextField("Search sets", text: $search, prompt: Text("Search by name, measurement or licence"))
                .textFieldStyle(.roundedBorder)
            if rows.isEmpty {
                ContentUnavailableView.search(text: search)
                    .frame(maxHeight: .infinity)
            } else {
                Table(rows, selection: $selection) {
                    TableColumn("Set") { set in
                        HStack(spacing: Theme.Space.half) {
                            Image(systemName: set.id == current ? "checkmark.circle.fill" : "circle")
                                .foregroundStyle(set.id == current ? Theme.accent : Color.secondary)
                                .accessibilityLabel(set.id == current ? "In use" : "")
                            Text(set.name)
                            if render.hrtfFit?.winner == set.id {
                                Text("Your fit").font(.caption.weight(.medium)).padding(.horizontal, Theme.Space.half)
                                    .background(Theme.accent.opacity(0.15), in: .capsule)
                                    .help("Find My HRTF chose this set")
                            }
                        }
                    }
                    .width(min: 160, ideal: 220)
                    TableColumn("Measurement", value: \.detail)
                    TableColumn("Licence", value: \.licence).width(min: 80, ideal: 120)
                }
                .frame(minHeight: 220)
                .contextMenu(forSelectionType: String.self) { _ in } primaryAction: { ids in
                    if let id = ids.first { use(id) }
                }
            }
            HStack {
                Button("Find My HRTF…", systemImage: "ear") {
                    dismiss()
                    session.isFittingHRTF = true
                }
                .disabled(session.hrtfSets.count < 2)
                .help("A two-minute listening test: which head lets you tell front from behind and up from down best")
                Button("Import SOFA File…") {
                    dismiss()
                    session.isImportingHRTF = true
                }
                .disabled(!session.engine.status.canRender)
                Spacer()
                Button("Cancel", role: .cancel) { dismiss() }.keyboardShortcut(.cancelAction)
                Button("Use Set") {
                    if let selection { use(selection) }
                }
                .keyboardShortcut(.defaultAction)
                .buttonStyle(.glassProminent)
                .disabled(selection == nil || selection == current)
            }
        }
        .padding(Theme.Space.three)
        .frame(width: 640)
        .frame(minHeight: 420, idealHeight: 520, maxHeight: 720)
        .onAppear { selection = current }
    }

    /// A set picked by hand drops the record of a test that chose another.
    private func use(_ id: String) {
        let set = id == Self.defaultRow ? nil : id
        render.hrtfSet = set
        if render.hrtfFit?.winner != set { render.hrtfFit = nil }
        dismiss()
    }
}
