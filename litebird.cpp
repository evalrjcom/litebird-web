// LiteBird - Lightweight browser inspired by Ladybird's modular design
// Pure C++ + FLTK + libcurl. Minimal footprint for Ubuntu i386 live / v86.
//
// Ladybird ideas used (simplified):
// - Separation of networking from UI/rendering (NetworkFetcher ≈ RequestServer)
// - Thin BrowserEngine abstraction (so a stronger renderer can be swapped later)
// - Event-driven callbacks
// - Controlled loading of untrusted content with clear error paths
//
// Audit fixes (2026-12-23): history stack correctness, temp-file robustness,
// basic URL sanitization, SSL toggle, improved error escaping, professional
// UI polish (colors, toolbar, refresh, status).

#include <FL/Fl.H>
#include <FL/Fl_Window.H>
#include <FL/Fl_Input.H>
#include <FL/Fl_Button.H>
#include <FL/Fl_Help_View.H>
#include <FL/Fl_Box.H>
#include <FL/Fl_Group.H>
#include <curl/curl.h>
#include <string>
#include <vector>
#include <fstream>
#include <iostream>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

// Simple HTML escape for error messages (prevents accidental markup injection)
static std::string htmlEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default:  out += c;
        }
    }
    return out;
}

class NetworkFetcher {
public:
    // ssl_verify can be toggled for constrained environments
    static std::string fetch(const std::string& url, bool ssl_verify = false) {
        CURL* curl = curl_easy_init();
        if (!curl) return errorPage("curl init failed");

        std::string response;
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](void* ptr, size_t size, size_t nmemb, void* user) -> size_t {
            static_cast<std::string*>(user)->append(static_cast<char*>(ptr), size * nmemb);
            return size * nmemb;
        });
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);          // bound redirects
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 25L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "LiteBird/1.1 (Ladybird-inspired)");
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, ssl_verify ? 1L : 0L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, ssl_verify ? 2L : 0L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);             // safer in multi-thread / signal-heavy envs

        CURLcode res = curl_easy_perform(curl);
        long code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
        curl_easy_cleanup(curl);

        if (res != CURLE_OK)
            return errorPage(std::string("Network: ") + curl_easy_strerror(res));
        if (code >= 400)
            return errorPage("HTTP " + std::to_string(code));
        if (response.empty())
            return errorPage("Empty body");
        return response;
    }

private:
    static std::string errorPage(const std::string& msg) {
        return "<html><head><title>LiteBird Error</title></head>"
               "<body style='font-family:sans-serif;margin:2em;color:#333'>"
               "<h1 style='color:#c0392b'>LiteBird</h1>"
               "<p>" + htmlEscape(msg) + "</p>"
               "<p><a href='https://example.com'>Try example.com</a></p>"
               "</body></html>";
    }
};

// Thin engine abstraction
class BrowserEngine {
public:
    static std::string load(const std::string& url, bool ssl_verify = false) {
        return NetworkFetcher::fetch(url, ssl_verify);
    }
};

class BrowserUI : public Fl_Window {
public:
    BrowserUI(int w, int h)
        : Fl_Window(w, h, "LiteBird"), hist_idx_(-1), ssl_verify_(false) {
        begin();

        // Dark-ish professional toolbar
        auto* toolbar = new Fl_Group(0, 0, w, 40);
        toolbar->color(fl_rgb_color(45, 45, 48));
        toolbar->box(FL_FLAT_BOX);

        url_ = new Fl_Input(70, 6, w - 280, 28);
        url_->value("https://example.com");
        url_->when(FL_WHEN_ENTER_KEY_ALWAYS);
        url_->callback(cb_go, this);
        url_->color(fl_rgb_color(30, 30, 32));
        url_->textcolor(FL_WHITE);
        url_->textfont(FL_COURIER);
        url_->textsize(13);

        auto* lbl = new Fl_Box(10, 6, 55, 28, "URL:");
        lbl->labelcolor(FL_WHITE);
        lbl->labelfont(FL_HELVETICA_BOLD);
        lbl->labelsize(12);

        auto* go = new Fl_Button(w - 200, 6, 55, 28, "Go");
        go->callback(cb_go, this);
        styleButton(go);

        auto* back = new Fl_Button(w - 140, 6, 55, 28, "Back");
        back->callback(cb_back, this);
        styleButton(back);

        auto* fwd = new Fl_Button(w - 80, 6, 55, 28, "Fwd");
        fwd->callback(cb_fwd, this);
        styleButton(fwd);

        auto* refresh = new Fl_Button(w - 20, 6, 0, 0, ""); // placeholder width adjusted below
        // Real refresh button
        refresh = new Fl_Button(w - 260, 6, 55, 28, "Reload");
        refresh->callback(cb_reload, this);
        styleButton(refresh);

        toolbar->end();

        view_ = new Fl_Help_View(0, 40, w, h - 70);
        view_->color(FL_WHITE);
        view_->textsize(14);
        view_->link(link_cb);
        view_->user_data(this);

        status_ = new Fl_Box(0, h - 30, w, 30, "Ready");
        status_->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
        status_->labelsize(11);
        status_->color(fl_rgb_color(40, 40, 42));
        status_->labelcolor(FL_WHITE);
        status_->box(FL_FLAT_BOX);

        end();
        resizable(view_);
        color(fl_rgb_color(30, 30, 32));
        show();
    }

    void navigate(const std::string& raw, bool push_history = true) {
        std::string url = sanitizeUrl(raw);
        if (url.empty()) {
            status_->copy_label("Invalid URL");
            return;
        }

        status_->copy_label("Loading...");
        Fl::flush();

        std::string html = BrowserEngine::load(url, ssl_verify_);

        loadHtmlIntoView(html);

        if (push_history) {
            // Truncate forward history on new navigation
            if (hist_idx_ >= 0 && hist_idx_ + 1 < static_cast<int>(hist_.size()))
                hist_.resize(hist_idx_ + 1);
            hist_.push_back(url);
            hist_idx_ = static_cast<int>(hist_.size()) - 1;
        }
        url_->value(url.c_str());
        status_->copy_label(url.c_str());
    }

private:
    Fl_Input* url_;
    Fl_Help_View* view_;
    Fl_Box* status_;
    std::vector<std::string> hist_;
    int hist_idx_;
    bool ssl_verify_;

    static void styleButton(Fl_Button* b) {
        b->color(fl_rgb_color(70, 130, 180));
        b->labelcolor(FL_WHITE);
        b->labelfont(FL_HELVETICA);
        b->labelsize(12);
    }

    static std::string sanitizeUrl(std::string u) {
        // Trim whitespace
        auto notspace = [](unsigned char c) { return !std::isspace(c); };
        u.erase(u.begin(), std::find_if(u.begin(), u.end(), notspace));
        u.erase(std::find_if(u.rbegin(), u.rend(), notspace).base(), u.end());
        if (u.empty()) return {};
        if (u.find("://") == std::string::npos)
            u = "https://" + u;
        // Reject obviously dangerous schemes
        if (u.rfind("javascript:", 0) == 0 || u.rfind("file:", 0) == 0 ||
            u.rfind("data:", 0) == 0)
            return {};
        return u;
    }

    void loadHtmlIntoView(const std::string& html) {
#ifdef _WIN32
        char tmpdir[MAX_PATH];
        char tmpfile[MAX_PATH];
        if (GetTempPathA(MAX_PATH, tmpdir) && GetTempFileNameA(tmpdir, "lb", 0, tmpfile)) {
            std::string path = std::string(tmpfile) + ".html";
            if (MoveFileA(tmpfile, path.c_str())) {
                std::ofstream ofs(path, std::ios::binary);
                if (ofs) {
                    ofs << html;
                    ofs.close();
                    view_->load(path.c_str());
                } else {
                    view_->value(html.c_str());
                }
                DeleteFileA(path.c_str());
            } else {
                DeleteFileA(tmpfile);
                view_->value(html.c_str());
            }
        } else {
            view_->value(html.c_str());
        }
#else
        char tmpl[] = "/tmp/lbXXXXXX";
        int fd = mkstemp(tmpl);
        if (fd >= 0) {
            std::string path = std::string(tmpl) + ".html";
            close(fd);
            if (rename(tmpl, path.c_str()) == 0) {
                std::ofstream ofs(path, std::ios::binary);
                if (ofs) {
                    ofs << html;
                    ofs.close();
                    view_->load(path.c_str());
                } else {
                    view_->value(html.c_str());
                }
                unlink(path.c_str());
            } else {
                unlink(tmpl);
                view_->value(html.c_str());
            }
        } else {
            view_->value(html.c_str());
        }
#endif
    }

    static void cb_go(Fl_Widget*, void* v) {
        auto* self = static_cast<BrowserUI*>(v);
        self->navigate(self->url_->value(), true);
    }
    static void cb_reload(Fl_Widget*, void* v) {
        auto* self = static_cast<BrowserUI*>(v);
        if (self->hist_idx_ >= 0)
            self->navigate(self->hist_[self->hist_idx_], false); // do not push duplicate
        else
            self->navigate(self->url_->value(), true);
    }
    static void cb_back(Fl_Widget*, void* v) {
        auto* self = static_cast<BrowserUI*>(v);
        if (self->hist_idx_ > 0) {
            self->hist_idx_--;
            self->navigate(self->hist_[self->hist_idx_], false); // no push
        }
    }
    static void cb_fwd(Fl_Widget*, void* v) {
        auto* self = static_cast<BrowserUI*>(v);
        if (self->hist_idx_ + 1 < static_cast<int>(self->hist_.size())) {
            self->hist_idx_++;
            self->navigate(self->hist_[self->hist_idx_], false); // no push
        }
    }

    static const char* link_cb(Fl_Widget* w, const char* uri) {
        auto* self = static_cast<BrowserUI*>(w->user_data());
        if (!self || !uri) return uri;
        std::string s(uri);
        if (s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0) {
            self->navigate(s, true);
            return nullptr; // handled
        }
        return uri; // let FLTK try relative or other
    }
};

int main(int argc, char** argv) {
    curl_global_init(CURL_GLOBAL_ALL);
    BrowserUI win(960, 700);
    if (argc > 1)
        win.navigate(argv[1], true);
    else
        win.navigate("https://example.com", true);
    int rc = Fl::run();
    curl_global_cleanup();
    return rc;
}
