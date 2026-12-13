// http_rpc.h - minimal blocking JSON-RPC over plain HTTP/1.1 (for a local node or an SSH tunnel to one).
// Apache-2.0.
#pragma once
#include <string>

struct HttpRpc {
    std::string host = "127.0.0.1";
    int port = 0;
    std::string path = "/";
    std::string auth_b64;          // "user:pass" in base64, empty = no Authorization header
    int timeout_ms = 30000;
    std::string err;

    // url: http://host:port[/path] ; userpass: "user:pass" or empty
    bool set_url(const std::string& url, const std::string& userpass);
    // POST {"jsonrpc":"1.0","id":id,"method":method,"params":params_json}; body = raw response body
    bool call(const std::string& method, const std::string& params_json, std::string& body, int timeout_ms = -1);
};
