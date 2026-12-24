// Draws the panel's picture for the README on a PC: tools/render_panel.sh
#include <cstdio>
#include "holes/holes_panel.h"
int main(int, char** argv) {
    handpeek::Settings s;
    s.diameter_cm = 40, s.feather_pct = 40, s.opacity_pct = 60;
    handpeek::HoleStatus st;
    st.hands = 2, st.tracker = true, st.link = 0, st.camera = true;
    st.room.state = peek::RoomCard::State::Here, st.room.parts = 15, st.room.things = 1;
    handpeek::PcCard pc;
    pc.installed = true, pc.state = "running";
    handpeek::HolesPanel p;
    p.version = argv[2];
    const auto& c = p.draw(s, 90, 85, 150, st, pc, false);
    FILE* f = fopen(argv[1], "wb");
    fwrite(c.data(), 1, static_cast<size_t>(c.width()) * c.height() * 4, f);
    fclose(f);
    printf("%d %d\n", c.width(), c.height());
}
