#include "ExternalOpenRequest.hpp"
#include <QCoreApplication>
#include <QUrlQuery>
#include <iostream>
#include <stdexcept>
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    auto require = [](bool ok, const char* message) { if (!ok) throw std::runtime_error(message); };
    try {
        ExternalOpenRequest request;
        QString error;
        const QString source = "https://example.com/model%20name.stl?signature=a%2Bb&other=1";
        QUrl link("gplatform://open"); QUrlQuery query;
        query.addQueryItem("file", QString::fromLatin1(QUrl::toPercentEncoding(source)));
        link.setQuery(query);
        require(parseExternalUrl(link, request, error), "valid encoded URL rejected");
        require(request.downloadUrl.toString(QUrl::FullyEncoded) == source, "signature or encoding changed");
        require(!parseExternalUrl(QUrl("gplatform://open?file=https%3A%2F%2Fexample.com%2Fa.stl&file=x"), request, error), "duplicate accepted");
        require(!parseExternalUrl(QUrl("gplatform://open?file=http%3A%2F%2Fexample.com%2Fa.stl"), request, error), "HTTP accepted");
        require(!parseExternalUrl(QUrl("gplatform://open?file=https%3A%2F%2Fexample.com%2Fa.stl&name=..%2Fa.stl"), request, error), "path filename accepted");
        require(!parseExternalUrl(QUrl("gplatform://open?file=https%3A%2F%2Fexample.com%2Fa.stl&name=a.3mf"), request, error), "conflicting extension accepted");
        require(!parseExternalUrl(QUrl("gplatform://open?file=https%3A%2F%2Fexample.com%2Fa.obj&name=a.stl"), request, error), "unsupported URL format disguised by name");
        require(parseExternalUrl(QUrl("gplatform://open?file=https%3A%2F%2Fexample.com%2F123&name=model.3mf"), request, error), "opaque endpoint rejected");
        auto parsed = parseStartupInputs({"app", "中文 model.stl", "project.3mf", "--restart"}, "/tmp");
        require(parsed.errors.isEmpty() && parsed.requests.size() == 2 && parsed.restartArguments == QStringList{"--restart"}, "one-shot inputs leaked to restart");
        require(parsed.requests[0].localPath == "/tmp/中文 model.stl", "relative path lost sender cwd");
        const auto cad = parseStartupInputs({"app", "a.StEp", "b.STP"}, "/tmp");
        require(cad.errors.isEmpty() && cad.requests.size() == 2 &&
            cad.requests[0].inputError.isEmpty() && cad.requests[1].inputError.isEmpty(),
            "normal STEP opening rejected mixed-case suffixes");
        const auto journal = parseStartupInputs({"app", "--", "中文 回放.GPJOURNAL"}, "/tmp");
        require(journal.requests.size() == 1 && journal.requests[0].inputError.isEmpty() &&
            journal.requests[0].localPath == "/tmp/中文 回放.GPJOURNAL" && journal.restartArguments.isEmpty(),
            "local Journal path was lost or leaked to restart");
        const QString id = "fa9762ec-4bb7-40ba-8b5e-47d60bf26ca5";
        const auto warm = parseStartupInputs({"app", "--journal-desktop-file", "/tmp/中文 回放.GPJOURNAL",
            "--journal-desktop-request", id}, "/tmp");
        require(warm.errors.isEmpty() && warm.dedicatedJournal && warm.requests.isEmpty() &&
            warm.desktopJournal.localPath == journal.requests[0].localPath && warm.desktopJournal.id == id &&
            warm.restartArguments.isEmpty(), "dedicated desktop playback became a normal open or a restart input");
        require(!parseStartupInputs({"app", "--journal-desktop-file", "/tmp/file.gpjournal"}, "/tmp").errors.isEmpty(),
            "desktop playback without its request id accepted");
        require(!parseStartupInputs({"app", "--ghost-port", "9999", "--journal-desktop-file", "/tmp/file.gpjournal",
            "--journal-desktop-request", id}, "/tmp").errors.isEmpty(), "native and RPC playback inputs mixed");
        require(!parseExternalUrl(QUrl("gplatform://open?file=https%3A%2F%2Fexample.com%2Fa.gpjournal"), request, error),
            "remote Journal accepted");
        require(!parseExternalUrl(QUrl("gplatform://open?file=https%3A%2F%2Fexample.com%2F123&name=a.gpjournal"), request, error),
            "remote Journal filename accepted");
        const auto mixed = parseStartupInputs({"app", "one.stl", "bad.obj", "two.stl"}, "/tmp");
        require(mixed.errors.isEmpty() && mixed.requests.size() == 3 &&
            !mixed.requests[1].inputError.isEmpty() && mixed.requests[2].inputError.isEmpty(),
            "invalid file swallowed valid batch members");
        const auto empty = parseStartupInputs({"app", "", "two.stl"}, "/tmp");
        require(empty.errors.isEmpty() && empty.requests.size() == 2 && !empty.requests[0].inputError.isEmpty(), "empty input swallowed valid file");
        auto dedicated = parseStartupInputs({"app", "--ghost-port", "bad", "--journal-replay-id", "owned"}, "/tmp");
        require(dedicated.dedicatedJournal && dedicated.errors.isEmpty() && dedicated.restartArguments.contains("bad"), "dedicated port diagnostic lost");
        require(!parseStartupInputs({"app", "--unknown", "model.stl"}, "/tmp").errors.isEmpty(), "unknown option ignored");
        std::cout << "PASS external inputs, URL encoding, filename policy, dedicated mode and restart filtering\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
