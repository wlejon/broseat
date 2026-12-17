#include "broseat/session.h"
#include "dbus/bus.h"
#include "common/close_fds.h"

#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace broseat {

namespace {

bool valid_unit_name(const std::string& name) {
    if (name.empty() || name.size() > 256 || name.front() == '-') return false;
    for (unsigned char c : name) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '_' || c == '-' || c == ':' || c == '@' || c == '\\';
        if (!ok) return false;
    }
    return true;
}

int run_systemctl_quiet(std::vector<std::string> args) {
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);

    const int fd_limit = detail::inherited_fd_limit();
    pid_t pid = ::fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            ::dup2(devnull, STDOUT_FILENO);
            ::dup2(devnull, STDERR_FILENO);
            if (devnull > 2) ::close(devnull);
        }
        // Nothing of the session's (seat, DRM, D-Bus) reaches systemctl.
        detail::close_inherited_fds(fd_limit);
        ::execvp(argv[0], argv.data());
        ::_exit(127);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

bool call_unit_mode_method(
    const std::string& member,
    const std::string& unit_name,
    const std::string& mode,
    std::string* error) {
    if (!valid_unit_name(unit_name)) {
        if (error) *error = "invalid systemd unit name";
        return false;
    }
    std::string dbus_err;
    auto user_bus = dbus::Bus::open_user(&dbus_err);
    if (user_bus) {
        sd_bus_message* m = nullptr;
        int r = sd_bus_message_new_method_call(
            user_bus->raw(), &m,
            "org.freedesktop.systemd1",
            "/org/freedesktop/systemd1",
            "org.freedesktop.systemd1.Manager",
            member.c_str());
        if (r >= 0) {
            sd_bus_message_append(m, "ss", unit_name.c_str(), mode.c_str());
            sd_bus_error err = SD_BUS_ERROR_NULL;
            sd_bus_message* reply = nullptr;
            r = sd_bus_call(user_bus->raw(), m, 0, &err, &reply);
            sd_bus_message_unref(m);
            if (r >= 0) {
                if (reply) sd_bus_message_unref(reply);
                return true;
            }
            if (err.message) dbus_err = err.message;
            sd_bus_error_free(&err);
        }
    }

    // Fallback to systemctl --user (no shell)
    std::string action = "start";
    if (member == "StopUnit") action = "stop";
    else if (member == "RestartUnit") action = "restart";

    int ret = run_systemctl_quiet({"systemctl", "--user", action, "--", unit_name});
    if (ret == 0) return true;

    if (error) {
        *error = dbus_err.empty() ? ("systemctl " + action + " failed") : dbus_err;
    }
    return false;
}

}  // namespace

bool start_unit(const std::string& unit_name, const std::string& mode, std::string* error) {
    return call_unit_mode_method("StartUnit", unit_name, mode, error);
}

bool stop_unit(const std::string& unit_name, const std::string& mode, std::string* error) {
    return call_unit_mode_method("StopUnit", unit_name, mode, error);
}

bool restart_unit(const std::string& unit_name, const std::string& mode, std::string* error) {
    return call_unit_mode_method("RestartUnit", unit_name, mode, error);
}

bool reset_failed_unit(const std::string& unit_name, std::string* error) {
    if (!valid_unit_name(unit_name)) {
        if (error) *error = "invalid systemd unit name";
        return false;
    }
    std::string dbus_err;
    auto user_bus = dbus::Bus::open_user(&dbus_err);
    if (user_bus) {
        sd_bus_message* m = nullptr;
        int r = sd_bus_message_new_method_call(
            user_bus->raw(), &m,
            "org.freedesktop.systemd1",
            "/org/freedesktop/systemd1",
            "org.freedesktop.systemd1.Manager",
            "ResetFailedUnit");
        if (r >= 0) {
            sd_bus_message_append(m, "s", unit_name.c_str());
            sd_bus_error err = SD_BUS_ERROR_NULL;
            sd_bus_message* reply = nullptr;
            r = sd_bus_call(user_bus->raw(), m, 0, &err, &reply);
            sd_bus_message_unref(m);
            if (r >= 0) {
                if (reply) sd_bus_message_unref(reply);
                return true;
            }
            if (err.message) dbus_err = err.message;
            sd_bus_error_free(&err);
        }
    }

    int ret = run_systemctl_quiet({"systemctl", "--user", "reset-failed", "--", unit_name});
    if (ret == 0) return true;

    if (error) {
        *error = dbus_err.empty() ? "reset-failed failed" : dbus_err;
    }
    return false;
}

bool is_unit_active(const std::string& unit_name, [[maybe_unused]] std::string* error) {
    if (!valid_unit_name(unit_name)) return false;
    std::string dbus_err;
    auto user_bus = dbus::Bus::open_user(&dbus_err);
    if (user_bus) {
        sd_bus_message* m = nullptr;
        int r = sd_bus_message_new_method_call(
            user_bus->raw(), &m,
            "org.freedesktop.systemd1",
            "/org/freedesktop/systemd1",
            "org.freedesktop.systemd1.Manager",
            "GetUnit");
        if (r >= 0) {
            sd_bus_message_append(m, "s", unit_name.c_str());
            sd_bus_error err = SD_BUS_ERROR_NULL;
            sd_bus_message* reply = nullptr;
            r = sd_bus_call(user_bus->raw(), m, 0, &err, &reply);
            sd_bus_message_unref(m);
            if (r >= 0 && reply) {
                const char* unit_path = nullptr;
                if (sd_bus_message_read(reply, "o", &unit_path) >= 0 && unit_path) {
                    std::string state;
                    if (user_bus->get_property_string(
                            "org.freedesktop.systemd1",
                            unit_path,
                            "org.freedesktop.systemd1.Unit",
                            "ActiveState",
                            &state)) {
                        sd_bus_message_unref(reply);
                        return state == "active";
                    }
                }
                sd_bus_message_unref(reply);
            }
            sd_bus_error_free(&err);
        }
    }

    return run_systemctl_quiet({"systemctl", "--user", "is-active", "--", unit_name}) == 0;
}

}  // namespace broseat
