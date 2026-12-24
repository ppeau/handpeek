// Tests on a PC (tools/calib_test.sh): the room calibration's steps (calib/calibration.h) with a made-up head and hands,
// the room's file (calib/room_data.h) through a move of SteamVR's space, and pictures of the panel and the cards.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>

#include "calib/calibration.h"
#include "calib/room_data.h"
#include "holes/holes_panel.h"

using namespace handpeek;
using C = Calibration;
namespace {
int failed = 0;
void ok(bool b, const char* what) { std::printf("%s %s\n", b ? "ok  " : "FAIL", what); failed += !b; }
std::string out;
void picture(const char* name, const Canvas& c, int w, int h) {
    if (FILE* f = std::fopen((out + "/" + name + ".rgba").c_str(), "wb")) {
        const int d[2] = {w, h};
        std::fwrite(d, 4, 2, f), std::fwrite(c.data(), 1, size_t(w) * h * 4, f), std::fclose(f);
    }
}
struct Sim {
    using M = C::Measure;
    C c;
    C::In in;
    std::map<C::Do, int> did;
    double turn = 0, up = 0;  // the head, degrees to the right of where it started, and up
    double rate = 20;    // searches a second of the tracker
    double searched = 0;
    bool learns = false; // a new room: its parts are learned as they are looked at, as RoomMap does
    explicit Sim(bool draw = false) { in.now = 1000000000, in.head = true, in.menu = true, c.start(in.now, draw); }
    void run(double s, int hz = 50) {
        for (int i = 0; i < s * hz; ++i) {
            in.now += 1000000000LL / hz;
            const double a = (30 + turn) / 57.29578;  // (the room's own direction is of no matter)
            in.right = {std::cos(a), 0, std::sin(a)};
            in.pitch = up / 57.29578;
            if (c.measuring() == M::Hidden) searched += rate / hz, in.runs = int(searched);
            if (learns && c.step() == C::Step::Look) {
                auto& m = in.sides;
                if (!m.have_front) m.have_front = true, m.front = a;
                if (const int i = peek::RoomSides::cell(m.look(in.right), in.pitch); i >= 0) m.state[i] = peek::RoomSides::Learned;
            }
            const C::Do d = c.update(in);
            if (d != C::Do::None) ++did[d];
        }
    }
    void press() { in.a = true, run(0.1), in.a = false, run(0.1); }
    void known() { in.room = C::Room::Known; for (auto& x : in.sides.state) x = peek::RoomSides::Learned; }
    void next() { in.a = in.held = true, run(1.1), in.a = false, run(0.1); }  // A held, the controller stays in the hand
    void to_look() { in.menu = false, run(0.2), next(), next(); }   // menu closed, Next, hands hidden, Next
    void look(double deg, double pitch = 0, double s = 2.2) { turn = deg, up = pitch, run(s); }
    // Everything from `from` to `to` (degrees), three heights
    void around(double from = -50, double to = 50) { for (double p : {0., 25., -30.}) for (double a = from; a <= to; a += 25) look(a, p); }
    void to_show() { to_look(), around(), in.held = false, run(4.2); }  // ... put down, 3, 2, 1
    void thing(double deg, double pitch) {
        const double a = (30 + deg) / 57.29578, p = pitch / 57.29578;
        in.things.push_back({std::sin(a) * std::cos(p), std::sin(p), -std::cos(a) * std::cos(p)});
        ++in.found;
    }
    void card(const char* name) { Canvas p(CalibCard::kW, CalibCard::kH); c.card().draw(p); picture(name, p, CalibCard::kW, CalibCard::kH); }
};
}  // namespace

int main(int argc, char** argv) {
    out = argc > 1 ? argv[1] : ".";
    using R = C::Room;
    using S = C::Step;
    using M = C::Measure;
    {   // a known room, everything goes well
        Sim s;
        s.known(), s.run(60);
        ok(s.c.step() == S::Menu && !s.c.key().empty(), "menu open: nothing starts");
        s.card("card_1menu");
        s.in.menu = false, s.run(120);
        ok(s.c.step() == S::Ready && s.c.card().a == "Hold for Next", "two minutes to read: still waits for Next");
        s.card("card_2next");
        s.in.a = true, s.run(0.6);
        ok(s.c.step() == S::Ready && std::fabs(s.c.card().next - 0.6f) < 0.03f, "A held 0.6 s: the green bar is at 60 %");
        s.card("card_2hold");
        s.in.a = false, s.run(0.5);
        ok(s.c.step() == S::Ready && s.c.card().next == 0, "let go: empty, nothing starts");
        s.in.a = true, s.run(5);
        ok(s.c.step() == S::Hide, "held 1 s: next card; still held: only one card");
        s.in.a = false, s.run(300);
        ok(s.c.step() == S::Hide && s.c.measuring() == M::None && !s.did[C::Do::Begin], "hide your hands: waits five minutes, nothing starts by itself");
        s.card("card_2hide");
        s.next();
        ok(s.c.step() == S::Look && s.did[C::Do::Begin] == 1 && !s.did[C::Do::LearnNew] && !s.did[C::Do::LearnMore] && s.c.measuring() == M::Hidden,
           "known room: measured, nothing learned again");
        s.run(5);
        ok(s.c.step() == S::Look && std::fabs(s.c.progress() - 1 / 15.0f) < 0.01f && s.c.parts().seen() == 1, "head not turned: one part of 15, no more");
        ok(s.c.card().title.compare(0, 4, "Look") == 0 && s.c.card().line == "This part was not checked yet.", "... and told which way");
        s.look(0, 25), s.look(0, -30);
        ok(s.c.parts().seen() == 3 && std::fabs(s.c.progress() - 0.2f) < 0.01f, "up and down count apart: 3 of 15");
        s.look(25, 0, 1.0);
        ok(s.c.parts().seen() == 3 && s.c.progress() > 0.22f, "a glance: the part has begun, it is not done");
        s.look(25), s.look(50), s.look(50, -30), s.look(25, 0, 0.3);
        s.card("card_3look");
        s.in.sure_hands = true, s.run(0.1);
        ok(s.c.card().line == "Your hands are in view: hide them.", "hands in view: said");
        s.in.sure_hands = false;
        s.thing(25, -30), s.look(25, -30, 1);
        ok(s.c.card().title == "Looks like a hand" && s.c.card().line == "But it is not one: remembered. Go on.", "a thing found: said");
        s.run(1.4);
        ok(s.c.parts().state[2 * 5 + 3] == RoomSides::Thing, "... and its part is orange");
        s.card("card_3thing");
        s.look(25, 25), s.look(50, 25), s.look(-25), s.look(-25, 25), s.look(-50), s.look(-50, 25), s.look(-25, -30);
        ok(s.c.step() == S::Look && s.c.parts().seen() == 14, "down on the left missed: 14 of 15, not done");
        s.look(0, 0, 4);
        s.card("card_3missed");
        ok(s.c.card().title == "Look down to the left", "... and told to go there");
        s.look(-50, -30);
        ok(s.c.step() == S::PutDown && s.c.measuring() == M::None, "all 15: done, the measure stops before the hands come back");
        s.in.hands = true, s.run(60);
        ok(s.c.step() == S::PutDown && s.c.measuring() == M::None, "controller in the hand: waits a minute, not measured");
        s.card("card_4down");
        s.in.held = false, s.run(0.5), s.in.held = true, s.run(0.1), s.in.held = false, s.run(0.9);
        ok(s.c.step() == S::PutDown, "fingers lifted for less than a second: not down");
        s.run(0.2);
        ok(s.c.step() == S::Down && s.c.card().right == "3" && s.c.measuring() == M::None, "put down: said, 3");
        s.card("card_5count");
        s.run(1), ok(s.c.card().right == "2", "... 2"), s.run(1), ok(s.c.card().right == "1" && s.c.card().line == "Next step in 1 second.", "... 1");
        s.in.held = true, s.run(0.1);
        ok(s.c.step() == S::PutDown, "taken again: the count stops, put it down");
        s.in.held = false, s.run(1.1), s.run(2.8);
        ok(s.c.step() == S::Down, "... and starts from 3 again");
        s.run(0.2);
        ok(s.c.step() == S::Show && s.c.progress() < 0.02f, "then the hands");
        s.in.hands = false, s.run(10);
        ok(s.c.progress() < 0.05f && s.c.card().title == "No hand seen", "no hand: no progress, and said");
        s.card("card_5nohand");
        s.in.hands = true, s.run(6);
        ok(std::fabs(s.c.progress() - 0.4f) < 0.03f && s.c.measuring() == M::Visible, "6 s of hands: 40 %");
        s.card("card_5show");
        s.run(9.2);
        ok(s.c.step() == S::Wait && s.did[C::Do::Finish] == 1, "15 s of hands: finished");
        s.c.finished(true, ""), s.run(300);
        s.card("card_6done");
        ok(!s.c.running() && s.c.step() == S::Done && s.c.card().line == "Please reopen the menu.", "done: stays, says to reopen the menu");
        s.in.menu = true, s.run(0.1);
        ok(s.c.step() == S::Off && s.did[C::Do::Close] == 1, "... until it is opened");
    }
    {   // the tracker searches slowly, or not at all: time alone never fills a part
        Sim s;
        s.known(), s.rate = 6, s.to_look(), s.run(4);
        ok(s.c.parts().seen() == 0 && s.c.progress() > 0.03f, "a slow tracker: 4 s are not enough");
        s.run(2.5);
        ok(s.c.parts().seen() == 1, "... until it searched everywhere once");
        Sim t;
        t.known(), t.rate = 0, t.to_look(), t.around();
        ok(t.c.progress() == 0 && t.c.card().line == "Waiting for the hand tracker...", "no hand tracker: nothing fills, and said");
    }
    for (double side : {1., -1.}) {   // the head only turns to one side from where it started
        for (int fresh = 0; fresh < 2; ++fresh) {
            Sim s;
            if (fresh) s.in.room = R::Unknown, s.learns = true; else s.known();
            s.to_look();
            if (fresh) ok(s.did[C::Do::Search] == 1 && s.did[C::Do::LearnNew] == 1, "new room: looked for once more, then learned");
            if (side > 0) s.around(0, 50); else s.around(-50, 0);
            s.run(120);
            ok(s.c.step() == S::Look && s.c.parts().seen() == 9, "the other side out of reach: never passes by itself");
            ok(s.c.card().title == "Can't turn that far?" && s.c.card().a == "Hold to skip", "... and asks");
            if (side > 0 && !fresh) s.card("card_3skip");
            s.look(side * -25, 0, 0.5);
            ok(s.c.card().a == "Hold to skip", "... a head that moves a little doesn't take the button away");
            if (fresh) s.look(side * -25, 0, 1.1);  // this part gets done while A is held
            s.next();
            ok(s.c.step() == S::PutDown && s.c.parts().count(RoomSides::ToSee) == (fresh ? 5 : 6), fresh ? "A held while a part gets done: skipped all the same" : "A held: skipped, 6 parts stay grey");
        }
    }
    {   // the room not found yet when the head starts to turn (seen on the headset: 9 s at 0 %, taken for a bug)
        Sim s;
        s.to_look();
        ok(s.c.step() == S::Look && s.did[C::Do::Begin] == 1 && s.c.measuring() == M::Hidden, "room still looked for: measured all the same");
        float was = s.c.progress();
        bool moves = true;
        for (double p : {0., 25., -30.})
            for (double a : {0., 25., 50., -25., -50.})
                for (int i = 0; i < 4; ++i) { s.look(a, p, 0.5); moves = moves && s.c.progress() > was; was = s.c.progress(); }
        ok(moves, "... the wheel moves every half second");
        s.run(1);
        ok(s.c.step() == S::Look && s.c.card().line == "Almost done: finding your room...", "... all looked at: says what it waits for");
        s.in.room = R::Unknown, s.run(0.1);
        s.in.room = R::Known, s.run(0.1);
        ok(s.did[C::Do::LearnNew] == 1 && s.c.step() == S::Look && s.c.card().line == "Almost done: keep looking around, slowly.", "new room: learned from there");
        for (int i = 0; i < 3; ++i) s.in.sides.state[5 + i] = peek::RoomSides::Learned, s.run(0.1);
        ok(s.c.step() == S::PutDown, "... done once learned");
        Sim t;
        t.to_look(), t.look(0), t.look(25), t.known(), t.around();
        ok(t.c.step() == S::PutDown && t.did[C::Do::UseRoom] == 1 && !t.did[C::Do::LearnNew], "found meanwhile: not learned again, nothing looked at is lost");
    }
    {   // a new room with little to see
        Sim s;
        s.in.room = R::Unknown, s.to_look(), s.in.room = R::Known, s.in.sides = {};
        s.around(), s.run(62);
        ok(s.c.step() == S::Look && s.c.card().line == "Not enough to see: turn on a light, or look elsewhere.", "nothing to learn: said, never passes");
        for (int i = 0; i < 3; ++i) s.in.sides.state[5 + i] = peek::RoomSides::Learned;
        s.run(0.2);
        ok(s.c.step() == S::PutDown, "three directions learned: goes on");
    }
    {   // in Zonepeek's editor: goes on by itself afterwards
        Sim s(true);
        s.known(), s.to_show(), s.in.hands = true, s.run(15.2);
        s.c.finished(true, "");
        ok(s.c.card().title == "Room calibrated" && s.c.card().line == "Now draw your zones.", "in the editor: now draw");
        s.card("card_6draw");
        s.run(3.2);
        ok(s.c.step() == S::Off, "... and goes on by itself");
    }
    {   // hold B to abandon
        Sim s;
        s.known(), s.to_look();
        s.in.b = true, s.run(1.3);
        ok(s.c.step() == S::Look && std::fabs(s.c.card().hold - 0.65f) < 0.02f, "B held 1.3 s: the bar is at two thirds");
        s.card("card_hold");
        s.in.b = false, s.run(1);
        ok(s.c.card().hold == 0 && s.c.step() == S::Look, "let go: empty, goes on");
        s.in.b = true, s.run(1.9);
        ok(!s.did[C::Do::Abandon], "1.9 s: not yet");
        s.run(0.2), s.in.b = false;
        ok(s.did[C::Do::Abandon] == 1 && s.c.step() == S::Abandoned && !s.c.running(), "2 s: abandoned");
        s.card("card_abandoned");
        s.run(5);
        ok(!s.c.key().empty(), "... and the card says to reopen the dashboard");
        s.in.menu = true, s.run(0.1);
        ok(s.c.step() == S::Off, "... until it is opened");
        for (int k = 0; k < 5; ++k) {   // it works on every step
            Sim t;
            t.known(), t.in.menu = false, t.run(0.2);
            if (k == 1) t.next();
            if (k == 2) t.to_look(), t.around();
            if (k == 3) t.to_show();
            if (k == 4) t.to_look(), t.around(), t.in.held = false, t.run(1.5);
            t.in.b = true, t.run(3.1);
            ok(t.did[C::Do::Abandon] == 1, k == 0 ? "B on the first card" : k == 1 ? "B on hide your hands" : k == 2 ? "B on put the controller down" : k == 3 ? "B with hands in view" : "B during 3, 2, 1");
        }
    }
    {   // the menu opened in the middle: a pause
        Sim s;
        s.known(), s.to_look(), s.look(0), s.look(25);
        const float p = s.c.progress();
        s.in.menu = true, s.in.b = true, s.run(100);
        ok(s.c.paused() && s.c.key().empty() && s.c.measuring() == M::None && s.c.step() == S::Look, "menu open: paused, card gone, nothing measured");
        s.in.b = false, s.in.menu = false, s.run(0.1);
        ok(s.c.step() == S::Hide && s.c.progress() == p, "menu closed: hide your hands again, nothing lost");
        s.next();
        ok(s.c.step() == S::Look && s.did[C::Do::Begin] == 1 && s.c.measuring() == M::Hidden, "... then goes on where it was");
        s.around();
        ok(s.c.step() == S::PutDown, "... to the end");
        s.in.a = true, s.in.menu = true, s.run(1), s.in.menu = false, s.run(1);
        ok(s.c.step() == S::PutDown, "A held while the menu closes: not a Next");
        s.in.a = s.in.held = false, s.run(2), s.in.menu = true, s.run(10), s.in.menu = false, s.in.held = true, s.run(5);
        ok(s.c.step() == S::PutDown, "menu opened during 3, 2, 1: put it down again");
        s.in.held = false, s.run(4.2), s.in.menu = true, s.run(5), s.in.menu = false, s.in.held = true, s.run(5);
        ok(s.c.step() == S::PutDown, "menu opened while the hands are measured: the same");
    }
    {   // someone who keeps the controller in the hand
        Sim s;
        s.known(), s.to_look();
        s.around();
        s.run(300);
        ok(s.c.step() == S::PutDown, "controller kept: waits five minutes");
        s.next();
        ok(s.c.step() == S::Show, "... until A is held");
        Sim t;  // the controller doesn't tell when it is touched
        t.known(), t.in.menu = false, t.run(0.2);
        for (int i = 0; i < 2; ++i) t.in.a = true, t.run(1.1), t.in.a = false, t.run(0.1);
        t.around();
        t.run(60);
        ok(t.c.step() == S::PutDown, "touch not reported: never taken for put down");
    }
    {   // nobody shows a hand; the room lost; no pictures
        Sim s;
        s.known(), s.to_show(), s.run(61);
        ok(s.c.step() == S::Failed && s.did[C::Do::GiveUp] == 1, "no hand for a minute: gives up");
        s.card("card_failed");
        Sim t;
        t.known(), t.to_show(), t.in.hands = true, t.run(5);
        const float p = t.c.progress();
        t.in.head = false, t.run(70);
        ok(t.c.step() == S::Show && t.c.progress() == p && t.c.card().title == "Finding your room", "room lost: hands don't count, and said");
        t.in.head = true, t.run(11);
        ok(t.did[C::Do::Finish] == 1, "found again: goes on");
        Sim u;
        u.in.room = R::NoPicture, u.to_look();
        ok(u.c.card().title == "No camera picture" && u.c.card().b, "no camera picture: said, and B still abandons");
    }
    {   // the room's file, and SteamVR's space moved by a restart
        const std::string dir = out + "/conf/rooms";
        mkdir((out + "/conf").c_str(), 0755);
        std::remove((dir + "/42.conf").c_str());
        ok(!any_room_data(dir), "no calibration yet");
        auto space = [](double deg, double x, double y, double z) {
            peek::Rigid m;
            const double a = deg / 57.29578;
            m.r[0][0] = std::cos(a), m.r[0][2] = std::sin(a), m.r[2][0] = -std::sin(a), m.r[2][2] = std::cos(a);
            m.t[0] = x, m.t[1] = y, m.t[2] = z;
            return m;
        };
        const peek::Rigid before = space(20, 1, 0.1, -2), after = space(-130.47, 0.3, 0.51, -1.1);  // raw -> room
        RoomData d;
        d.calibrated = true, d.show = 0.55f, d.parts = "111110211111100";
        const std::string tc = out + "/conf/tracker.user.conf";
        if (FILE* f = std::fopen(tc.c_str(), "w")) std::fprintf(f, "# x\nmediapipe_min_palm = 0.12\nzones = 1:0 2:3\n"), std::fclose(f);
        d.tracker = read_tracker_settings(tc);
        d.places = {{0.2f, 0.9f, -0.4f}, {-0.3f, 0.8f, -0.5f}};
        d.spots = {{{0, 1.2f, 0}, {0, 0, -1}, 0, true}};
        ok(save_room_data(dir, 42, d.moved(before)) && any_room_data(dir), "saved in the room's space");
        RoomData l;
        ok(load_room_data(dir, 42, l) && l.places.size() == 2 && l.spots.size() == 1 && l.parts == d.parts && l.parts_seen() == 12 && std::fabs(l.show - 0.55f) < 1e-3f, "read back");
        const RoomData n = l.moved(after.inverse());
        double worst = 0;  // the same real points, as seen in the space after the restart
        const peek::Rigid move = after.inverse() * before;
        for (int i = 0; i < 2; ++i) {
            const auto q = move.apply(d.places[i].x, d.places[i].y, d.places[i].z);
            worst = std::max(worst, std::hypot(q[0] - n.places[i].x, q[1] - n.places[i].y, q[2] - n.places[i].z));
        }
        const auto e = move.apply(0, 1.2, 0), t = move.apply(0, 1.2, -1);
        const V3f dir_now = n.spots[0].dir;
        worst = std::max(worst, std::hypot(t[0] - e[0] - dir_now.x, t[1] - e[1] - dir_now.y, t[2] - e[2] - dir_now.z));
        std::printf("     %.2f mm off after the move\n", worst * 1000);
        ok(worst < 0.001, "after a restart: places and spots where they were");
        ok(l.tracker.size() == 2 && !put_tracker_settings(tc, l.tracker), "the tracker's settings: same, file left alone");
        std::remove(tc.c_str());
        ok(put_tracker_settings(tc, l.tracker) && read_tracker_settings(tc) == d.tracker, "... another room's: put back");
        ok(!load_room_data(dir, 43, l) && l.places.empty(), "another room: nothing");
    }
    HolesPanel panel;
    panel.version = "v2.0.0";
    HoleStatus st;
    st.hands = 2, st.tracker = st.compositor = true, st.link = 0;
    using P = peek::RoomCard::State;
    struct { peek::RoomCard r; const char* name; } rooms[] = {{{P::Here, 13, 2, 6, ""}, "panel_here"}, {{P::Here, -1, 0, 0, ""}, "panel_old"}, {{P::Finding}, "panel_finding"},
        {{P::NotHere}, "panel_nothere"}, {{P::NoPicture}, "panel_nopicture"}, {{P::Calibrating, -1, 0, 0, "Paused: close the menu to go on"}, "panel_calibrating"}};
    for (auto& r : rooms) {
        st.room = r.r;
        picture(r.name, panel.draw(Settings{}, 95, 100, 100, st, PcCard{}, false), HolesPanel::kW, HolesPanel::kH);
    }
    std::printf(failed ? "%d FAILED\n" : "all passed\n", failed);
    return failed != 0;
}
