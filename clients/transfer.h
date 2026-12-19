#pragma once
#include <functional>
#include <string>
#include <vector>

// All I/O is synchronous; serialize on the widget's background transfer worker.
// Throws std::exception with a UTF-8 message. Never log pairing URLs or tokens.
namespace tx {
struct Item {
    std::string id;
    std::wstring name;
    long long size = 0, expires = 0;
    bool outgoing = false;
    bool damaged = false;
};
struct Status {
    std::string state; // alone, waiting, pending, paired
    std::wstring code, url;
    long long expires = 0; // Unix milliseconds
    bool confirmed = false; // pending but approved locally
};
using Progress = std::function<bool(int)>; // 0..100, false requests cancellation

void configure(const std::wstring& origin, const std::wstring& stateDir);
std::string bootstrapHash();
Status status();
Status invite();
Status confirm();
void revoke();
std::vector<Item> list();
void remove(const std::string& id);
void send(const std::wstring& path, const Progress& progress);
std::wstring receive(const std::string& id, const std::wstring& folder, const Progress& progress);
} // namespace tx
