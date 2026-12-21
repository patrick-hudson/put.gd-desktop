#pragma once
#include <QFile>
#include <cstring>

namespace putgd::http {
// The request body: bytes before the file, the file, bytes after it; or nothing at all,
// for a request that has no body. It can be read exactly once. Qt Network silently sends
// a request again when the server closes the connection before replying; a body it
// cannot rewind turns that into an error, so no upload is ever repeated behind put.gd's
// back. That is why a request without a body is sent with an empty one.
class Body final : public QIODevice {
public:
    Body(QByteArray before, const QString& path, qint64 fileBytes, QByteArray after)
        : before_(std::move(before)), after_(std::move(after)), file_(path), fileBytes_(path.isEmpty() ? 0 : fileBytes) {}
    bool open(OpenMode mode) override {
        if (fileBytes_ > 0 && !file_.open(QIODevice::ReadOnly)) return false;
        return QIODevice::open(mode);
    }
    void close() override { file_.close(); QIODevice::close(); }
    bool isSequential() const override { return true; }
    qint64 total() const { return before_.size() + fileBytes_ + after_.size(); }
    qint64 bytesAvailable() const override { return (total() - read_) + QIODevice::bytesAvailable(); }
    bool atEnd() const override { return read_ >= total() && QIODevice::bytesAvailable() == 0; }
    bool reset() override { return false; }
    // Never zero. Newer Qt drops an upload device of size zero from a request whose
    // method expects no body, and with it the one thing that keeps the request from
    // being sent again. What is sent is the Content-Length set on the request: for an
    // empty body that is 0, and Qt then reads nothing from here.
    qint64 size() const override { return qMax<qint64>(total(), 1); }
    // Every byte has been handed to the transport: the server may have the whole request.
    bool consumed() const { return read_ >= total(); }
    qint64 fileBytes() const { return fileBytes_; }
protected:
    qint64 readData(char* data, qint64 maximum) override {
        qint64 done = 0;
        while (done < maximum && read_ < total()) {
            qint64 n = 0;
            if (read_ < before_.size()) {
                n = qMin(maximum - done, before_.size() - read_);
                std::memcpy(data + done, before_.constData() + read_, size_t(n));
            } else if (read_ < before_.size() + fileBytes_) {
                n = file_.read(data + done, qMin(maximum - done, before_.size() + fileBytes_ - read_));
                if (n <= 0) { failed_ = true; return done > 0 ? done : -1; }
            } else {
                const auto offset = read_ - before_.size() - fileBytes_;
                n = qMin(maximum - done, after_.size() - offset);
                std::memcpy(data + done, after_.constData() + offset, size_t(n));
            }
            read_ += n;
            done += n;
        }
        if (done == 0) return read_ >= total() ? -1 : 0;
        return done;
    }
    qint64 writeData(const char*, qint64) override { return -1; }
private:
    QByteArray before_, after_;
    QFile file_;
    qint64 fileBytes_ = 0, read_ = 0;
    bool failed_ = false;
};
}
