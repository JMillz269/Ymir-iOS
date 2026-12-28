import SwiftUI
import UIKit

// MARK: - Credits

/// A person or a project that is credited.
struct Credit: Decodable, Identifiable {
    let name: String
    let by: String?
    let about: String?
    let license: String?
    let url: String?
    /// The file with the text of the license
    let text: String?

    var id: String { name }

    var link: URL? {
        url.flatMap { URL(string: $0) }
    }
}

/// The license and the credits, from the files embedded into the app (see res/ios/credits).
struct Credits: Decodable {
    struct Group: Decodable, Identifiable {
        let title: String
        let items: [Credit]

        var id: String { title }
    }

    let people: [Credit]
    /// Contributors to Ymir that are missing in the list the Ymir project keeps
    let moreContributors: [String]
    let adapted: [Credit]
    let libraries: [Credit]
    let fonts: [Credit]
    let thanks: [Group]

    static let shared: Credits? = {
        guard let data = YmirHost.creditsFile("credits.json")?.data(using: .utf8) else { return nil }
        return try? JSONDecoder().decode(Credits.self, from: data)
    }()

    /// Everybody in the list of the Ymir project, and those missing there.
    var contributors: String {
        let listed = (YmirHost.creditsFile("contributors.txt") ?? "")
            .components(separatedBy: .newlines)
            .map { $0.trimmingCharacters(in: .whitespaces) }
            .filter { !$0.isEmpty }
        return (listed + moreContributors)
            .sorted { $0.localizedCaseInsensitiveCompare($1) == .orderedAscending }
            .joined(separator: ", ")
    }

    static func licenseText(_ file: String) -> String {
        YmirHost.creditsFile("licenses/" + file).map(unwrapped) ?? ""
    }

    /// License texts have line breaks after about 75 characters, too many for the width of a phone. This joins the lines
    /// of every paragraph, so that they wrap where the screen ends.
    static func unwrapped(_ text: String) -> String {
        let matches = { (line: String, pattern: String) in line.range(of: pattern, options: .regularExpression) != nil }
        var result = ""
        var previous = ""
        for rawLine in text.components(separatedBy: "\n") {
            let line = rawLine.trimmingCharacters(in: .whitespacesAndNewlines)
            // What stays on a line of its own: what follows a short line (a title, the end of a paragraph), lines drawn
            // with characters, the items of lists, and copyright notices
            let startsLine = line.isEmpty || previous.count < 40
                || matches(line, "^[=*-]{3,}") || matches(previous, "^[=*-]{3,}")
                || matches(line, "^[*•-]\\s")
                || (matches(line, "^([0-9]{1,2}[.)]|\\(?[a-zA-Z0-9]\\))\\s") && matches(previous, "[.:;,]$|(and|or)$"))
                || matches(line, "^(Copyright|SPDX)") || (matches(previous, "^Copyright") && matches(line, "^[A-Z]"))
            if !startsLine {
                result += " "
            } else if !result.isEmpty {
                result += "\n"
            }
            result += line
            previous = line
        }
        return result.trimmingCharacters(in: .whitespacesAndNewlines)
    }
}

// MARK: - About

/// What the app is, its license, and everybody whose work is in it.
struct AboutView: View {
    private let credits = Credits.shared

    private var version: String {
        Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "?"
    }

    var body: some View {
        GlassForm {
            GlassSection {
                HStack {
                    Text("Ymir for iOS")
                        .font(.headline)
                    Spacer(minLength: 8)
                    Text(version)
                        .foregroundStyle(.secondary)
                }
                WrappedText(
                    "A Sega Saturn emulator for iPhone and iPad. This is a version of Ymir that JMillz269 has modified for iOS "
                        + "since 2026, with the help of AI. It is not made or supported by the developers of Ymir."
                )
            }

            GlassSection {
                NavigationLink {
                    LicenseTextView(title: "GNU GPL v3", text: Credits.licenseText("GPL-3.0.txt"))
                } label: {
                    CreditRow(title: "GNU General Public License", detail: "Version 3", symbol: "chevron.right")
                }
                .buttonStyle(.plain)
                LinkRow(title: "Source code of this app", address: "https://github.com/JMillz269/Ymir-iOS")
                LinkRow(title: "The original Ymir", address: "https://github.com/ymir-emu/Ymir")
                LinkRow(title: "Support the developer of Ymir", address: "https://www.patreon.com/StrikerX3")
            } header: {
                Text("License")
            } footer: {
                WrappedText(
                    "Copyright © the Ymir contributors. Ymir is free software: you can use it, change it and pass it on "
                        + "under the terms of the GNU General Public License, version 3. It comes without any warranty."
                )
            }

            if let credits {
                people(credits)
                GlassSection {
                    ForEach(credits.adapted) { credit in
                        CreditLink(credit: credit)
                    }
                } header: {
                    Text("Code from other projects")
                }
                GlassSection {
                    listLink("Libraries", credits.libraries)
                    listLink("Fonts", credits.fonts)
                } header: {
                    Text("Built with")
                }
                ForEach(credits.thanks) { group in
                    GlassSection {
                        ForEach(group.items) { credit in
                            LinkRow(title: credit.name, detail: credit.by, address: credit.url)
                        }
                    } header: {
                        Text(group.title)
                    }
                }
            }
        }
        .navigationTitle("About")
        .navigationBarTitleDisplayMode(.inline)
    }

    private func people(_ credits: Credits) -> some View {
        GlassSection {
            ForEach(credits.people) { person in
                LinkRow(title: person.name, detail: person.about, address: person.url)
            }
            VStack(alignment: .leading, spacing: 4) {
                Text("Contributors to Ymir")
                WrappedText(credits.contributors)
            }
        } header: {
            Text("People")
        } footer: {
            WrappedText(
                "The app icon is the logo of the Ymir project. JMillz269 made the artwork of the on-screen controller "
                    + "with the help of Grok."
            )
        }
    }

    private func listLink(_ title: String, _ list: [Credit]) -> some View {
        NavigationLink {
            GlassForm {
                GlassSection {
                    ForEach(list) { credit in
                        CreditLink(credit: credit)
                    }
                }
            }
            .navigationTitle(title)
            .navigationBarTitleDisplayMode(.inline)
        } label: {
            CreditRow(title: title, value: "\(list.count)", symbol: "chevron.right")
        }
        .buttonStyle(.plain)
    }
}

// MARK: - Rows

private struct CreditRow: View {
    let title: String
    var detail: String?
    var value: String?
    var symbol: String?

    var body: some View {
        HStack(spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                Text(title)
                    .foregroundStyle(.primary)
                    .lineLimit(1)
                if let detail {
                    Text(detail)
                        .font(.footnote)
                        .foregroundStyle(.secondary)
                        .lineLimit(1)
                }
            }
            Spacer(minLength: 8)
            if let value {
                Text(value)
                    .font(.footnote)
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                    .fixedSize()
            }
            if let symbol {
                Image(systemName: symbol)
                    .font(.footnote.weight(.semibold))
                    .foregroundStyle(.tertiary)
            }
        }
        .contentShape(Rectangle())
    }
}

/// A row that opens a web page, if there is one.
private struct LinkRow: View {
    let title: String
    var detail: String?
    let address: String?

    var body: some View {
        if let url = address.flatMap({ URL(string: $0) }) {
            Link(destination: url) {
                CreditRow(title: title, detail: detail, symbol: "arrow.up.right")
            }
            .buttonStyle(.plain)
        } else {
            CreditRow(title: title, detail: detail)
        }
    }
}

/// A row that opens the page of a project, with its license.
private struct CreditLink: View {
    let credit: Credit

    var body: some View {
        NavigationLink {
            LicenseTextView(title: credit.name, text: page)
        } label: {
            CreditRow(title: credit.name, detail: credit.by, value: credit.license, symbol: "chevron.right")
        }
        .buttonStyle(.plain)
    }

    private var page: String {
        var parts: [String] = []
        if let by = credit.by { parts.append("By " + by) }
        if let about = credit.about { parts.append(about) }
        if let url = credit.url { parts.append(url) }
        if let license = credit.license { parts.append("License: " + license) }
        if let file = credit.text { parts.append(Credits.licenseText(file)) }
        return parts.joined(separator: "\n\n")
    }
}

// MARK: - License text

/// A page of text that can be scrolled and copied, with links that can be tapped.
struct LicenseTextView: View {
    private let title: String
    private let text: () -> String

    /// (the text isn't made before the page is shown: links make their pages when they are drawn)
    init(title: String, text: @escaping @autoclosure () -> String) {
        self.title = title
        self.text = text
    }

    var body: some View {
        ScrollingText(text: text())
            .background(YmirBackdrop())
            .navigationTitle(title)
            .navigationBarTitleDisplayMode(.inline)
    }
}

/// (a UIKit text view: it only lays out what is on the screen, and the licenses are too long for a single `Text`)
private struct ScrollingText: UIViewRepresentable {
    let text: String

    func makeUIView(context: Context) -> UITextView {
        let view = UITextView()
        view.isEditable = false
        view.dataDetectorTypes = [.link]
        view.backgroundColor = .clear
        view.font = UIFont.preferredFont(forTextStyle: .footnote)
        view.adjustsFontForContentSizeCategory = true
        view.textColor = .label
        view.alwaysBounceVertical = true
        view.textContainerInset = UIEdgeInsets(top: 12, left: 14, bottom: 24, right: 14)
        view.text = text
        return view
    }

    func updateUIView(_ view: UITextView, context: Context) {
        if view.text != text {
            view.text = text
        }
    }
}
