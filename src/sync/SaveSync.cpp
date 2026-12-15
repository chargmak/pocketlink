#include "sync/SaveSync.h"

#include <nlohmann/json.hpp>

#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>

#include "net/Http.h"
#include "sync/Sha256.h"

using json = nlohmann::json;

namespace pl {

namespace {
constexpr const char* kKind = "save";

std::string trimSlash(std::string s) {
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
}

std::string errorText(const net::Response& r) {
    if (r.status == 0) return r.error.empty() ? "no connection" : r.error;
    try {
        auto j = json::parse(r.text());
        if (j.contains("error")) return j["error"].get<std::string>();
    } catch (...) {
    }
    return "server error " + std::to_string(r.status);
}
}  // namespace

const char* outcomeName(SaveSync::Outcome o) {
    switch (o) {
    case SaveSync::Outcome::NotPaired: return "not paired";
    case SaveSync::Outcome::UpToDate: return "up to date";
    case SaveSync::Outcome::Downloaded: return "downloaded";
    case SaveSync::Outcome::Uploaded: return "uploaded";
    case SaveSync::Outcome::Conflict: return "conflict";
    case SaveSync::Outcome::Offline: return "offline";
    default: return "error";
    }
}

SaveSync::SaveSync(std::string stateFile) : file_(std::move(stateFile)) { load(); }

void SaveSync::load() {
    std::ifstream in(file_);
    if (!in) return;
    try {
        json j = json::parse(in);
        st_.server = j.value("server", "");
        st_.token = j.value("token", "");
        st_.device = j.value("device", "");
        if (j.contains("base")) st_.base = j["base"].get<std::map<std::string, std::string>>();
    } catch (...) {
        st_ = {};
    }
}

void SaveSync::save() const {
    json j = {{"server", st_.server}, {"token", st_.token}, {"device", st_.device}, {"base", st_.base}};
    std::string tmp = file_ + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        out << j.dump(2);
    }
    std::remove(file_.c_str());
    std::rename(tmp.c_str(), file_.c_str());
}

bool SaveSync::paired() const {
    std::lock_guard lk(mu_);
    return !st_.token.empty() && !st_.server.empty();
}
std::string SaveSync::server() const {
    std::lock_guard lk(mu_);
    return st_.server;
}
std::string SaveSync::deviceName() const {
    std::lock_guard lk(mu_);
    return st_.device;
}
void SaveSync::setDeviceName(const std::string& name) {
    std::lock_guard lk(mu_);
    st_.device = name;
    save();
}

bool SaveSync::createAccount(const std::string& server, std::string* error) {
    net::Request rq;
    rq.method = "POST";
    rq.url = trimSlash(server) + "/v1/groups";
    auto r = net::send(rq);
    if (!r.ok()) {
        if (error) *error = errorText(r);
        return false;
    }
    std::lock_guard lk(mu_);
    try {
        st_.token = json::parse(r.text()).at("token").get<std::string>();
    } catch (...) {
        if (error) *error = "unexpected server reply";
        return false;
    }
    st_.server = trimSlash(server);
    st_.base.clear();
    save();
    return true;
}

bool SaveSync::joinWithCode(const std::string& server, const std::string& code, std::string* error) {
    net::Request rq;
    rq.method = "POST";
    rq.url = trimSlash(server) + "/v1/pair/redeem";
    rq.headers["content-type"] = "application/json";
    std::string body = json{{"code", code}}.dump();
    rq.body.assign(body.begin(), body.end());
    auto r = net::send(rq);
    if (!r.ok()) {
        if (error) *error = errorText(r);
        return false;
    }
    std::lock_guard lk(mu_);
    try {
        st_.token = json::parse(r.text()).at("token").get<std::string>();
    } catch (...) {
        if (error) *error = "unexpected server reply";
        return false;
    }
    st_.server = trimSlash(server);
    st_.base.clear();  // never synced as this account on this device
    save();
    return true;
}

std::string SaveSync::makePairingCode(std::string* error) {
    net::Request rq;
    rq.method = "POST";
    {
        std::lock_guard lk(mu_);
        rq.url = st_.server + "/v1/pair";
        rq.headers["authorization"] = "Bearer " + st_.token;
    }
    auto r = net::send(rq);
    if (!r.ok()) {
        if (error) *error = errorText(r);
        return {};
    }
    try {
        return json::parse(r.text()).at("code").get<std::string>();
    } catch (...) {
        if (error) *error = "unexpected server reply";
        return {};
    }
}

void SaveSync::unpair() {
    std::lock_guard lk(mu_);
    st_.token.clear();
    st_.base.clear();
    save();
}

std::string SaveSync::cloudName(const std::string& title, uint32_t crc) {
    std::string clean;
    for (char c : title) {
        if (std::isalnum(static_cast<unsigned char>(c))) clean += c;
        else if (!clean.empty() && clean.back() != '_') clean += '_';
    }
    while (!clean.empty() && clean.back() == '_') clean.pop_back();
    if (clean.empty()) clean = "GAME";
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%08X", crc);
    return clean + "-" + buf + ".sav";
}

bool SaveSync::isBlank(const std::vector<uint8_t>& d) {
    if (d.empty()) return true;
    bool zeros = true, ones = true;
    for (uint8_t b : d) {
        zeros &= b == 0x00;
        ones &= b == 0xFF;
        if (!zeros && !ones) return false;
    }
    return true;
}

SaveSync::Result SaveSync::download(const std::string& name, const std::string& sha) {
    net::Request rq;
    {
        std::lock_guard lk(mu_);
        rq.url = st_.server + "/v1/files/" + kKind + "/" + net::urlEncode(name);
        rq.headers["authorization"] = "Bearer " + st_.token;
    }
    auto r = net::send(rq);
    Result res;
    if (!r.ok()) {
        res.outcome = r.status == 0 ? Outcome::Offline : Outcome::Error;
        res.message = errorText(r);
        return res;
    }
    std::string got = sha256Hex(r.body.data(), r.body.size());
    if (!sha.empty() && got != sha) {
        res.outcome = Outcome::Error;
        res.message = "download was corrupted";
        return res;
    }
    std::lock_guard lk(mu_);
    st_.base[name] = got;
    save();
    res.outcome = Outcome::Downloaded;
    res.data = std::move(r.body);
    res.message = "Loaded the newer save from the cloud";
    return res;
}

SaveSync::Result SaveSync::upload(const std::string& name, const std::vector<uint8_t>& local,
                                  const std::string& baseSha) {
    net::Request rq;
    rq.method = "PUT";
    {
        std::lock_guard lk(mu_);
        rq.url = st_.server + "/v1/files/" + kKind + "/" + net::urlEncode(name);
        rq.headers["authorization"] = "Bearer " + st_.token;
        rq.headers["x-device"] = st_.device;
    }
    rq.headers["x-base-sha256"] = baseSha.empty() ? "none" : baseSha;
    rq.headers["content-type"] = "application/octet-stream";
    rq.body = local;
    auto r = net::send(rq);
    Result res;
    if (r.status == 409) {
        res.outcome = Outcome::Conflict;
        try {
            res.otherDevice = json::parse(r.text())["current"].value("device", "");
        } catch (...) {
        }
        res.message = "This save was also changed on another device";
        return res;
    }
    if (!r.ok()) {
        res.outcome = r.status == 0 ? Outcome::Offline : Outcome::Error;
        res.message = errorText(r);
        return res;
    }
    std::lock_guard lk(mu_);
    st_.base[name] = sha256Hex(local.data(), local.size());
    save();
    res.outcome = Outcome::Uploaded;
    res.message = "Save backed up to the cloud";
    return res;
}

SaveSync::Result SaveSync::syncOnLoad(const std::string& name, const std::vector<uint8_t>& local) {
    Result res;
    if (!paired()) {
        res.outcome = Outcome::NotPaired;
        return res;
    }
    // What does the cloud have?
    net::Request rq;
    std::string base;
    {
        std::lock_guard lk(mu_);
        rq.url = st_.server + "/v1/files";
        rq.headers["authorization"] = "Bearer " + st_.token;
        auto it = st_.base.find(name);
        if (it != st_.base.end()) base = it->second;
    }
    rq.timeoutSeconds = 8;
    auto r = net::send(rq);
    if (!r.ok()) {
        res.outcome = r.status == 0 ? Outcome::Offline : Outcome::Error;
        res.message = errorText(r);
        return res;
    }
    std::string remote;
    std::string remoteDevice;
    try {
        const json listing = json::parse(r.text());
        for (const auto& f : listing.at("files")) {
            if (f.value("kind", "") == kKind && f.value("name", "") == name) {
                remote = f.value("sha256", "");
                remoteDevice = f.value("device", "");
            }
        }
    } catch (...) {
        res.message = "unexpected server reply";
        return res;
    }

    const bool blank = isBlank(local);
    const std::string localSha = blank ? "" : sha256Hex(local.data(), local.size());

    if (remote.empty()) {  // cloud has nothing yet
        if (blank) {
            res.outcome = Outcome::UpToDate;
            return res;
        }
        return upload(name, local, "");
    }
    if (localSha == remote) {
        std::lock_guard lk(mu_);
        st_.base[name] = remote;
        save();
        res.outcome = Outcome::UpToDate;
        return res;
    }
    const bool localChanged = !blank && localSha != base;
    const bool remoteChanged = remote != base;
    if (!localChanged) return download(name, remote);
    if (!remoteChanged) return upload(name, local, base);
    res.outcome = Outcome::Conflict;
    res.otherDevice = remoteDevice;
    res.message = "This save was changed here and on " + (remoteDevice.empty() ? "another device" : remoteDevice);
    return res;
}

SaveSync::Result SaveSync::push(const std::string& name, const std::vector<uint8_t>& local) {
    Result res;
    if (!paired()) {
        res.outcome = Outcome::NotPaired;
        return res;
    }
    if (isBlank(local)) {
        res.outcome = Outcome::UpToDate;
        return res;
    }
    std::string base;
    {
        std::lock_guard lk(mu_);
        auto it = st_.base.find(name);
        if (it != st_.base.end()) base = it->second;
    }
    if (sha256Hex(local.data(), local.size()) == base) {
        res.outcome = Outcome::UpToDate;
        return res;
    }
    return upload(name, local, base);
}

bool SaveSync::fetch(const std::string& name, std::vector<uint8_t>* out) {
    net::Request rq;
    {
        std::lock_guard lk(mu_);
        rq.url = st_.server + "/v1/files/" + kKind + "/" + net::urlEncode(name);
        rq.headers["authorization"] = "Bearer " + st_.token;
    }
    auto r = net::send(rq);
    if (!r.ok()) return false;
    *out = std::move(r.body);
    return true;
}

SaveSync::Result SaveSync::resolve(const std::string& name, const std::vector<uint8_t>& local, bool keepLocal) {
    if (keepLocal) return upload(name, local, "force");
    return download(name, "");
}

}  // namespace pl
