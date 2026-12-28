#include "shell/control.hpp"

#include "base/limits.hpp"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <utility>

namespace minnow::shell {
namespace {

// More than this at once is a mistake somewhere.
constexpr std::size_t most_clients = 16;
// What may wait for a client that does not read.
constexpr std::size_t most_waiting = std::size_t{8} << 20;

sockaddr_un address(const std::string &path) {
    sockaddr_un result{};
    result.sun_family = AF_UNIX;
    std::memcpy(result.sun_path, path.c_str(), path.size() + 1);
    return result;
}

Fd open_socket() {
    return Fd(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
}

bool same_user(int fd) {
    ucred peer{};
    socklen_t size = sizeof(peer);
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 && peer.uid == getuid();
}

} // namespace

struct Control::Request::Client : std::enable_shared_from_this<Client> {
    explicit Client(Fd socket) noexcept : fd(std::move(socket)) {}

    Fd fd;
    Loop::Watch watch;
    std::string input, output;
    bool done = false; // it has said everything
    int waiting = 0;   // answers it has not got yet

    void flush() {
        while (!output.empty()) {
            const auto sent = ::send(fd.get(), output.data(), output.size(), MSG_NOSIGNAL);
            if (sent < 0) {
                if (errno == EINTR) {
                    continue;
                }
                if (errno != EAGAIN) {
                    output.clear();
                    done = true;
                }
                break;
            }
            output.erase(0, static_cast<std::size_t>(sent));
        }
    }
    // A client that is done only waits for the rest of its answers.
    bool over() const { return done && output.empty() && waiting == 0; }
    void update() {
        // Shutting down makes the loop notice, and drop the client from there.
        if (over()) {
            shutdown(fd.get(), SHUT_RDWR);
        }
        watch.change((done ? 0U : unsigned{EPOLLIN}) | (output.empty() ? 0U : unsigned{EPOLLOUT}));
    }
};

Control::Request::Request(std::weak_ptr<Client> client, ctl::Document document)
    : client_(std::move(client)), document_(std::move(document)) {
    auto *root = yyjson_doc_get_root(document_.get());
    method_ = ctl::text_of(yyjson_obj_get(root, "method"));
    id_ = yyjson_obj_get(root, "id");
    if (auto *params = yyjson_obj_get(root, "params"); yyjson_is_obj(params)) {
        params_ = params;
    }
}

void Control::Request::send(yyjson_mut_doc *doc, yyjson_mut_val *root) const {
    const auto client = client_.lock();
    if (!client) {
        return;
    }
    yyjson_mut_doc_set_root(doc, root);
    client->output += ctl::to_text(doc) + "\n";
    --client->waiting;
    if (client->output.size() > most_waiting) {
        client->output.clear();
        client->done = true;
    }
    client->flush();
    client->update();
}

namespace {

yyjson_mut_val *reply(yyjson_mut_doc *doc, yyjson_val *id, bool ok) {
    auto *root = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_int(doc, root, "v", ctl::version);
    yyjson_mut_obj_add_val(doc, root, "id",
                           id ? yyjson_val_mut_copy(doc, id) : yyjson_mut_null(doc));
    yyjson_mut_obj_add_bool(doc, root, "ok", ok);
    return root;
}

} // namespace

void Control::Request::answer(const std::function<void(yyjson_mut_doc *, yyjson_mut_val *)> &fill) {
    const ctl::NewDocument doc(yyjson_mut_doc_new(nullptr));
    auto *root = reply(doc.get(), id_, true);
    auto *result = yyjson_mut_obj_add_obj(doc.get(), root, "result");
    if (fill) {
        fill(doc.get(), result);
    }
    send(doc.get(), root);
}

void Control::Request::refuse(std::string_view code, std::string_view message) {
    const ctl::NewDocument doc(yyjson_mut_doc_new(nullptr));
    auto *root = reply(doc.get(), id_, false);
    auto *error = yyjson_mut_obj_add_obj(doc.get(), root, "error");
    yyjson_mut_obj_add_strn(doc.get(), error, "code", code.data(), code.size());
    yyjson_mut_obj_add_strn(doc.get(), error, "message", message.data(), message.size());
    send(doc.get(), root);
}

Control::Control(Loop &loop, std::string path, Handler handler)
    : loop_(loop), path_(std::move(path)), handler_(std::move(handler)),
      retry_(loop, [this] { watch_.change(EPOLLIN); }) {}

Control::~Control() {
    if (socket_) {
        unlink(path_.c_str());
    }
}

Result<std::unique_ptr<Control>> Control::create(Loop &loop, std::string path, Handler handler) {
    std::unique_ptr<Control> control(new Control(loop, std::move(path), std::move(handler)));
    if (auto listening = control->listen(); !listening) {
        return std::unexpected(std::move(listening.error()));
    }
    return control;
}

Result<void> Control::listen() {
    const auto folder = path_.substr(0, path_.rfind('/'));
    if (mkdir(folder.c_str(), 0700) != 0 && errno != EEXIST) {
        return system_failure("Could not create " + folder, errno);
    }
    struct stat info{};
    if (lstat(folder.c_str(), &info) != 0 || !S_ISDIR(info.st_mode) || info.st_uid != getuid()) {
        return failure("The folder " + folder + " belongs to someone else");
    }
    if ((info.st_mode & 077) != 0 && chmod(folder.c_str(), 0700) != 0) {
        return system_failure("Could not protect " + folder, errno);
    }

    // Two that start at the same moment must not take the socket from each other.
    const Fd lock(open((path_ + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (!lock || flock(lock.get(), LOCK_EX) != 0) {
        return system_failure("Could not open " + path_ + ".lock", errno);
    }
    const auto place = address(path_);
    const auto *generic = reinterpret_cast<const sockaddr *>(&place);
    const auto other = open_socket();
    if (other && (connect(other.get(), generic, sizeof(place)) == 0 || errno == EAGAIN)) {
        return failure("Minnow is already running on this display", EADDRINUSE);
    }
    unlink(path_.c_str()); // left behind after a crash
    auto fd = open_socket();
    if (!fd || bind(fd.get(), generic, sizeof(place)) != 0 ||
        ::listen(fd.get(), static_cast<int>(most_clients)) != 0) {
        return system_failure("Could not listen on " + path_, errno);
    }
    auto watch = loop_.watch(fd.get(), EPOLLIN, [this](std::uint32_t) { accept(); });
    if (!watch) {
        return std::unexpected(std::move(watch.error()));
    }
    socket_ = std::move(fd);
    watch_ = std::move(*watch);
    return {};
}

void Control::accept() {
    Fd fd(accept4(socket_.get(), nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK));
    if (!fd && (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM)) {
        // The client keeps waiting, so the loop would call this again at once.
        watch_.change(0);
        retry_.start(std::chrono::seconds(1));
        return;
    }
    if (!fd || !same_user(fd.get()) || clients_.size() >= most_clients) {
        return;
    }
    auto client = std::make_shared<Request::Client>(std::move(fd));
    auto watch =
        loop_.watch(client->fd.get(), EPOLLIN, [this, client = client.get()](std::uint32_t events) {
            ready(client->shared_from_this(), events);
        });
    if (watch) {
        client->watch = std::move(*watch);
        clients_.push_back(std::move(client));
    }
}

void Control::ready(const std::shared_ptr<Request::Client> &client, std::uint32_t events) {
    if ((events & EPOLLIN) != 0 && !client->done) {
        char buffer[4096];
        const auto size = read(client->fd.get(), buffer, sizeof(buffer));
        if (size > 0) {
            client->input.append(buffer, static_cast<std::size_t>(size));
        } else if (size == 0 || (errno != EAGAIN && errno != EINTR)) {
            client->done = true;
        }
        for (auto end = client->input.find('\n'); end != std::string::npos && !client->done;
             end = client->input.find('\n')) {
            const auto line = client->input.substr(0, end);
            client->input.erase(0, end + 1);
            handle(client, line);
        }
        if (client->input.size() > limits::message) {
            client->done = true;
        }
    }
    client->flush();
    if ((events & (EPOLLHUP | EPOLLERR)) != 0 || client->over()) {
        std::erase(clients_, client);
        return;
    }
    client->update();
}

void Control::handle(const std::shared_ptr<Request::Client> &client, std::string_view line) {
    ++client->waiting;
    Request request(client, ctl::parse(line));
    auto *root = yyjson_doc_get_root(request.document_.get());
    if (!yyjson_is_obj(root) || request.method_.empty()) {
        request.refuse("bad-request", "This is not a request");
    } else if (yyjson_get_int(yyjson_obj_get(root, "v")) != ctl::version) {
        request.refuse("bad-version", "This version of Minnow speaks another language");
    } else {
        handler_(std::move(request));
    }
}

} // namespace minnow::shell
