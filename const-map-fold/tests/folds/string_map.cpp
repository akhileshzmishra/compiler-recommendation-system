// Internal-linkage const map, std::string keys.
#include <map>
#include <string>
const std::map<std::string, int> ports = {
    {"http", 80}, {"https", 443}, {"ssh", 22}, {"smtp", 25}, {"a-key-longer-than-sso-buffer", 9999}};

int at_const() { return ports.at("https"); }
int at_const_long() { return ports.at("a-key-longer-than-sso-buffer"); }
int find_missing() { auto it = ports.find("gopher"); return it == ports.end() ? -1 : it->second; }
int at_runtime(const std::string &k) { return ports.at(k); }
int find_runtime(const std::string &k) { auto it = ports.find(k); return it == ports.end() ? -1 : it->second; }
