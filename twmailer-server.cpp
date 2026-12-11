#include "common.h"
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <ostream>
#include <ranges>
#include <vector>
#include <sys/file.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include "ldap_auth.h"
#include <sys/wait.h>
#include <errno.h>
#define MAX_LOGIN_ATTEMPTS 3
#define BLACKLIST_SECONDS 60

static std::filesystem::path spool;
static std::filesystem::path blacklist_path() { return spool / ".blacklist"; }
static std::filesystem::path blacklist_lock_path() { return spool / ".blacklist.lock"; }
bool IS_RUNNING=true;

// This helper class acts as a RAII-wrapper around flock(), so that the lock is automatically released when the scope where it was created is left
class File_Lock {
public:
    File_Lock(const std::filesystem::path &path, const int op) : fd(open(path.c_str(), O_RDWR | O_CREAT, 0664)) {
        if (fd >= 0 && flock(fd, op) != 0) {
            close(fd);
            fd = -1;
        }
    }
    ~File_Lock() {
        if (fd >= 0) close(fd);
    }
    File_Lock(const File_Lock &) = delete; // When copied, the destructor would close the fd twice
    File_Lock &operator=(const File_Lock &) = delete;

    [[nodiscard]] bool ok() const { return fd >= 0; }

private:
    int fd;
};

struct Login_Record {
    int fails = 0;
    time_t locked_until = 0;
};
// The key is composed of ip & username, since login attempts are counted per user & ip
using Login_Records = std::map<std::pair<std::string,std::string>, Login_Record>;

static Login_Records load_records(const time_t now) {
    Login_Records records;
    std::ifstream file(blacklist_path());
    std::string ip, username;
    Login_Record record;
    while (file >> ip >> username >> record.fails >> record.locked_until) {
        if (record.locked_until != 0 && record.locked_until <= now) continue; // Drop expired entries, keep pending fail counters
        records[{ip, username}] = record;
    }
    return records;
}

static bool save_records(const Login_Records &records) {
    const std::filesystem::path tmp = spool / "blacklist.tmp";
    {
        std::ofstream file(tmp);
        for (auto &[key, record]: records) {
            file << key.first << ' ' << key.second << ' ' << record.fails << ' ' << record.locked_until << '\n';
        }
        file.flush();
        if (!file.good()) return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, blacklist_path(), ec);
    return !ec;
}

static bool is_blacklisted(const Login_Records &records, const std::string &ip, const time_t now) {
    return std::any_of(records.begin(), records.end(), [&](const auto &record) {
        return record.first.first == ip && record.second.locked_until > now;
    });
}

static std::filesystem::path lock_path(const std::string &username) {
    return spool / (username + ".lock");
}

static bool validate_username(const std::string &username) {
    if (username.empty() || username.size() > 8) return false;
    return std::all_of(username.begin(), username.end(), [](const char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z');
    });
}

static std::vector<std::filesystem::path> get_messages(const std::string &username) {
    std::vector<std::pair<long, std::filesystem::path>> unsorted_messages;
    for (std::error_code ec; const auto &entry : std::filesystem::directory_iterator(spool/username, ec)) {
        if (entry.path().extension() == ".msg") {
            unsorted_messages.emplace_back(strtol(entry.path().stem().string().c_str(), nullptr, 10), entry.path());
        }
    }
    std::sort(unsorted_messages.begin(), unsorted_messages.end());
    std::vector<std::filesystem::path> sorted_messages;
    for (const auto &message: unsorted_messages | std::views::values) sorted_messages.push_back(message);
    return sorted_messages;
}

static bool find_message(const std::string &username, const std::string &number, std::filesystem::path &out) {
    if (!validate_username(username) || number.empty() || !std::all_of(number.begin(), number.end(), ::isdigit))
        return false;
    const auto messages = get_messages(username);
    const size_t n = stoul(number);
    if (n < 1 || n > messages.size()) return false;
    out = messages[n-1]; // n - 1, since the message numbers are 1-based
    return true;
}

static bool handleLogin(LineReader &in, const int fd, std::string &session_username, const std::string &ip) {
    std::string username, password;
    if (!in.readLine(username) || !in.readLine(password)) return false;
    session_username.clear(); // Logout the current user if there is one already logged in
    if (!validate_username(username)) return sendAll(fd, "ERR\n");
    {
        const File_Lock lock(blacklist_lock_path(), LOCK_EX);
        if (!lock.ok()) return sendAll(fd, "ERR\n");
        const time_t now = std::time(nullptr);
        Login_Records records = load_records(now);
        // Check if blacklisted before asking LDAP
        if (is_blacklisted(records, ip, now)) {
            std::cout << "Login refused, IP blacklisted: " << ip << std::endl;
            return sendAll(fd, "ERR\n");
        }
        if (ldap_authenticate(username, password)) {
            records.erase({ip, username});
            if (!save_records(records))//save records to properly reset the counter on successful login.
            {
                std::cerr << "Failed to save blacklist" << std::endl;
            }
        }
        else {
            if (auto &[fails, locked_until] = records[ {ip, username}]; ++fails >= MAX_LOGIN_ATTEMPTS) {
                locked_until = now + BLACKLIST_SECONDS;
                std::cout << "Blacklisting " << ip << " for " << BLACKLIST_SECONDS << " seconds" << std::endl;
            }
            if (!save_records(records)) std::cerr << "Failed to save blacklist" << std::endl;
            std::cout << "Login failed: " << username << std::endl;
            return sendAll(fd, "ERR\n");
        }
    }
    session_username = username;
    std::cout << "Login valid: " << session_username << std::endl;
    return sendAll(fd, "OK\n");
}

static bool handleSend(LineReader &in, const int fd, std::string &session_username) {
    std::string receiver, subject, line, body;
    if (!in.readLine(receiver) || !in.readLine(subject)) return false;
    while (true) {
        if (!in.readLine(line)) return false;
        if (line == ".") break;
        body += line + "\n";
    }
    if (session_username.empty() || !validate_username(receiver) || subject.size() > 80) {
        std::cerr << "SEND rejected: not logged in / invalid receiver / subject too long" << std::endl;
        return sendAll(fd, "ERR\n");
    }
    const File_Lock lock(lock_path(receiver), LOCK_EX);
    if (!lock.ok()) return sendAll(fd, "ERR\n");
    std::error_code ec;
    std::filesystem::create_directories(spool/receiver , ec);
    const auto messages = get_messages(receiver);
    long next = messages.empty() ? 1 : strtol(messages.back().stem().string().c_str(), nullptr, 10) + 1;
    std::ofstream out(spool/receiver/(std::to_string(next)+".msg"));
    out << session_username << "\n" << receiver << "\n" << subject << "\n" << body << std::flush;
    if (!out) {
        std::cerr << "Failed to write to message file" << std::endl;
        return sendAll(fd, "ERR\n");
    }
    return sendAll(fd, "OK\n");
}

static bool handleList(const int fd, std::string &session_username) {
    if (session_username.empty()) return sendAll(fd, "0\n");
    std::ostringstream out;
    {
        // Create shared lock while reading the messages & release it before sending to avoid unnecessary locking while nothing is being read any more
        if (const File_Lock lock(lock_path(session_username), LOCK_SH); !lock.ok()) return sendAll(fd, "0\n");
        auto messages = get_messages(session_username);
        out << messages.size() << "\n";
        for (const auto &message: messages) {
            std::ifstream file(message);
            std::string sender, receiver, subject;
            std::getline(file, sender);
            std::getline(file, receiver);
            std::getline(file, subject);
            out << subject << "\n";
        }
    }
    return sendAll(fd, out.str());
}

static bool handleRead(LineReader &in, const int fd, std::string &session_username) {
    std::string message_number;
    if (!in.readLine(message_number)) return false;
    if (session_username.empty()) return sendAll(fd, "ERR\n");
    std::stringstream ss;
    {
        // Same as handle list, shared lock while reading, which is released before sending
        const File_Lock lock(lock_path(session_username), LOCK_SH);
        std::filesystem::path path;
        if (!lock.ok() || !find_message(session_username, message_number, path)) return sendAll(fd, "ERR\n");
        std::ifstream file(path);
        ss << file.rdbuf();
    }
    return sendAll(fd, "OK\n" + ss.str() + ".\n");
}

static bool handleDel(LineReader &in, const int fd, const std::string &session_username) {
    std::string message_number;
    if (!in.readLine(message_number)) return false;
    if (session_username.empty()) return sendAll(fd, "ERR\n");
    const File_Lock lock(lock_path(session_username), LOCK_EX);
    if (std::filesystem::path path; !lock.ok() || !find_message(session_username, message_number, path) || !std::filesystem::remove(path))
        return sendAll(fd, "ERR\n");
    return sendAll(fd, "OK\n");
}

static void serve_client(const int fd, const std::string &ip) {
    LineReader in(fd);
    std::string cmd;
    std::string session_username;
    while (in.readLine(cmd)) {
        bool ok;
        if (cmd == "LOGIN") ok = handleLogin(in, fd, session_username, ip);
        else if (cmd == "SEND") ok = handleSend(in, fd, session_username);
        else if (cmd == "LIST") ok = handleList(fd, session_username);
        else if (cmd == "READ") ok = handleRead(in, fd, session_username);
        else if (cmd == "DEL") ok = handleDel(in, fd, session_username);
        else if (cmd == "QUIT") { std::cout << "QUIT" << std::endl; return; }
        else { std::cerr << "Unknown command: " << cmd << std::endl; ok = sendAll(fd, "ERR\n"); }
        if (!ok) { std::cerr << "Failed to send" << std::endl; return; }
    }
}

void shutdownHandler(int)
{
    std::cout << "\rShutting down...\n" << std::endl;   //carriage return to block the bad looking "^C" that gets printed to console when doing Ctrl+C
    IS_RUNNING = false;
}

int main(const int argc, const char **argv) {
    if (argc != 3) {
        std::cerr << "Usage: " << argv[0] << "<port> <mail-spool-directory>" << std::endl;
        return 1;
    }
    const long port = strtol(argv[1], nullptr, 10);
    if (port < 1 || port > 65535) { std::cerr << "Invalid port number" << std::endl; return 1; }
    spool = std::filesystem::path(argv[2]);
    std::error_code ec;
    std::filesystem::create_directories(spool, ec);
    if (ec) { std::cerr << "Failed to create spool directory: " << ec.message() << std::endl; return 1; }
    signal(SIGPIPE, SIG_IGN); // We ignore a SIGPIPE, so that a disappeared client doesn't kill the server
    signal(SIGCHLD, SIG_IGN); //same reason as above
    struct sigaction sa{};
    sa.sa_handler = shutdownHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, nullptr);
    int server_socket = socket(AF_INET, SOCK_STREAM, 0);
    if (server_socket < 0) { perror("socket"); return 1; }
    // Set the socket-option "Reuse Address", so that the server can reuse its port immediately after restarting & bypasses the default TCP "TIME_WAIT"
    int yes = 1;
    setsockopt(server_socket, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(int));
    // Set the sever address to 0.0.0.0:PORT, so it binds to all available interfaces on the defined port
    sockaddr_in server_address{};
    server_address.sin_family = AF_INET;
    server_address.sin_addr.s_addr = INADDR_ANY;
    server_address.sin_port = htons(static_cast<uint16_t>(port));
    // Bind the socket to the address...
    if (bind(server_socket, reinterpret_cast<sockaddr*>(&server_address), sizeof(server_address)) < 0) { perror("bind"); return 1; }
    // ... and start listening
    if (listen(server_socket, 5) < 0) { perror("listen"); return 1; }
    std::cout << "Listening on port " << port << std::endl;

    while (IS_RUNNING) {
        while (true)    //this while loop is so that we don't keep the program blocked waiting for children
        {
            pid_t pid = waitpid(-1, nullptr, WNOHANG);
            if (pid==0)
            {
                break;
            }
            if (errno == ECHILD)
            {
                break;
            }
        }
        sockaddr_in client_address{};
        socklen_t client_address_length = sizeof(client_address);
        int fd = accept(server_socket, reinterpret_cast<sockaddr*>(&client_address), &client_address_length);
        if (fd < 0) {
            if (errno == EINTR) continue; // Stray system interrupts shouldn't kill the server, so we ignore them
            perror("accept");
            break;
        }
        std::string client_ip = inet_ntoa(client_address.sin_addr);
        std::cout << "Client connected:" << client_ip << std::endl;
        const pid_t pid = fork();
        if (pid == 0)
        {
            close(server_socket); //child does not accept new connection
            serve_client(fd, client_ip);
            close(fd);
            std::cout << "Client disconnected" << std::endl;
            _exit(0); //_exit doesn't run any clean-up which is unnecessary for a fork because the parent does it anyway.
        }
        if (pid < 0)
        {
            perror("fork");
            close(fd);
        }
    }
    while (true)
    {
        pid_t pid = wait(nullptr);
        if (pid == -1 || errno == ECHILD) break;
    }
    close(server_socket);
    return 0;
}
