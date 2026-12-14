// Regression for returning from the SMB browser to the Music player.
#include <chrono>
#include <ctime>
#if !defined(CLOCK_MONOTONIC)
#define CLOCK_MONOTONIC 1
inline int clock_gettime(int, struct timespec* value) {
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    value->tv_sec = static_cast<time_t>(ns / 1000000000LL);
    value->tv_nsec = static_cast<long>(ns % 1000000000LL);
    return 0;
}
#endif

#include "app/vintendo_music_adapter.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>

namespace ipc = vintendo::music::ipc;
using vintendo::providers::MusicTransport;
using vintendo::providers::ProviderCardSnapshot;
using vintendo::providers::ProviderCommand;
using vintendo::providers::ProviderCommandResult;
using vintendo::providers::VintendoMusicAdapter;

struct Fixture {
    unsigned browse_requests = 0;
    unsigned last_operation = 0;
    std::uint32_t last_value = 0;
    char last_query[256]{};
    unsigned fail_browse = 0;
    ipc::ShareSettings saved{};
};

static int exchange(void* opaque, const ipc::Header& request, const void* input, void* output,
                    std::size_t capacity, ipc::Header* response) {
    auto& fixture = *static_cast<Fixture*>(opaque);
    fixture.last_operation = request.operation;
    const auto* request_payload=static_cast<const ipc::Request*>(input);
    fixture.last_value=request_payload?request_payload->value:0;
    if(request_payload&&request.payload_size==sizeof(ipc::Request))std::snprintf(fixture.last_query,sizeof fixture.last_query,"%s",request_payload->query);
    response->kind = ipc::Kind::Response;
    response->operation = request.operation;
    response->request_id = request.request_id;

    if (request.operation == static_cast<unsigned>(ipc::Operation::Status)) {
        ipc::Status status{};
        status.playback = ipc::Playback::Stopped;
        status.source = ipc::Source::Smb;
        status.independent_volume = 50;
        status.library_count = 16;
        response->payload_size = sizeof status;
        assert(capacity >= sizeof status);
        std::memcpy(output, &status, sizeof status);
        return static_cast<int>(sizeof status);
    }
    if (request.operation == static_cast<unsigned>(ipc::Operation::BrowseFolders)) {
        ++fixture.browse_requests;
        if (fixture.fail_browse) { --fixture.fail_browse; return -3006; }
        ipc::Page page{};
        const auto page_number=request_payload?request_payload->page:0;
        page.header.total=404;
        if(request_payload&&request_payload->value){
            page.header.offset=192;page.header.reserved=3;page.header.count=16;
        }else{
            page.header.offset=page_number*16;page.header.count=16;
        }
        for(unsigned i=0;i<page.header.count;i++){
            page.items[i].item_kind = ipc::ItemKind::Folder;
            std::snprintf(page.items[i].title, sizeof page.items[i].title, "%s Folder %02u",
                request_payload&&request_payload->value?"M":"A",i);
            std::snprintf(page.items[i].artwork_path,sizeof page.items[i].artwork_path,"%s",page.items[i].title);
        }
        response->payload_size = sizeof page;
        assert(capacity >= sizeof page);
        std::memcpy(output, &page, sizeof page);
        return static_cast<int>(sizeof page);
    }
    if (request.operation == static_cast<unsigned>(ipc::Operation::GetShare) ||
        request.operation == static_cast<unsigned>(ipc::Operation::SaveShare)) {
        if (request.operation == static_cast<unsigned>(ipc::Operation::SaveShare)) {
            assert(request.payload_size == sizeof(ipc::ShareSettings));
            fixture.saved = *static_cast<const ipc::ShareSettings*>(input);
        }
        ipc::ShareSettings reply = fixture.saved;
        reply.has_password = reply.password[0] != 0;
        for (char& c : reply.password) c = 0;
        std::memcpy(output, &reply, sizeof reply);
        return static_cast<int>(sizeof reply);
    }
    assert(false && "unexpected VMT1 operation");
    return -1;
}

// A share slower than the request deadline: the list is asked for again.
static void slow_share() {
    for (unsigned failures : {1u, 2u, 5u}) {
        Fixture fixture; fixture.fail_browse = failures;
        VintendoMusicAdapter adapter(MusicTransport{exchange, &fixture});
        adapter.update(1000);
        vintendo::providers::ProviderCommand open{}; vintendo::providers::ProviderCommandResult result{};
        std::snprintf(open.control_id, sizeof open.control_id, "browse-smb");
        adapter.execute(open, result);
        adapter.update(2000);
        assert(fixture.browse_requests == 1);
        adapter.update(2100); // spaced, so the worker keeps reporting in between
        assert(fixture.browse_requests == 1);
        vintendo::providers::ProviderCardSnapshot card{};
        assert(adapter.snapshot(card));
        assert(std::strcmp(card.controls[0].value_text, "Loading…") == 0);
        for (unsigned ms = 2300; ms < 8000; ms += 100) adapter.update(ms);
        assert(fixture.browse_requests == (failures < 3 ? failures + 1 : 3));
        assert(adapter.snapshot(card));
        if (failures < 3) assert(std::strcmp(card.controls[1].id, "folder-item") == 0);
        else assert(std::strncmp(card.controls[0].value_text, "Music share didn't", 18) == 0);
    }
}

int main() {
    slow_share();
    Fixture fixture{};
    VintendoMusicAdapter adapter(MusicTransport{exchange, &fixture});
    adapter.initialize_runtime();
    adapter.update(1000); // live status

    ProviderCardSnapshot snapshot{};
    assert(adapter.snapshot(snapshot));
    // Player order matches the card: lyrics, transport, then the settings rows.
    assert(snapshot.control_count == 13);
    assert(std::strcmp(snapshot.controls[11].id, "phone") == 0);
    assert(std::strcmp(snapshot.controls[0].id, "lyrics") == 0);
    assert(std::strcmp(snapshot.controls[3].id, "playback") == 0);
    assert(std::strcmp(snapshot.controls[6].id, "volume") == 0);
    assert(std::strcmp(snapshot.controls[9].id, "browse-smb") == 0);
    assert(std::strcmp(snapshot.controls[9].label, "Browse SMB Folders") == 0);
    assert(std::strcmp(snapshot.controls[10].id, "library-view") == 0);
    assert(std::strcmp(snapshot.controls[10].items[snapshot.controls[10].selected], "Albums") == 0);

    ProviderCommandResult result{};
    ProviderCommand view{};
    std::snprintf(view.control_id, sizeof view.control_id, "library-view");
    view.selected = 1; // Left/right picks Artists without a request.
    assert(adapter.execute(view, result));
    assert(fixture.browse_requests == 0);
    assert(adapter.snapshot(snapshot));
    assert(snapshot.controls[10].selected == 1);

    ProviderCommand category{};
    std::snprintf(category.control_id, sizeof category.control_id, "browse-smb");
    assert(adapter.execute(category, result)); // direct entry; no category cycling
    adapter.update(2000);
    assert(fixture.browse_requests == 1);
    assert(fixture.last_operation == static_cast<unsigned>(ipc::Operation::BrowseFolders));

    assert(adapter.snapshot(snapshot));
    assert(snapshot.control_count == 7); // back row, five items, letter rail
    assert(std::strcmp(snapshot.controls[0].id, "now-playing") == 0);
    assert(std::strcmp(snapshot.controls[1].id, "folder-item") == 0);
    assert(std::strcmp(snapshot.controls[6].id,"folder-letter")==0);
    assert(snapshot.controls[6].item_count==27);
    assert(snapshot.can_page_next);
    assert(!snapshot.can_page_previous);

    ProviderCommand jump{};
    std::snprintf(jump.control_id,sizeof jump.control_id,"folder-letter");
    jump.selected=13; // M
    jump.checked=true; // ←/→ jumps straight to the letter.
    assert(adapter.execute(jump,result));
    adapter.update(2500);
    assert(fixture.browse_requests==2);
    assert(fixture.last_operation==static_cast<unsigned>(ipc::Operation::BrowseFolders));
    assert(fixture.last_value=='M');
    assert(fixture.last_query[0]==0);
    assert(adapter.consume_selection_hint()==4); // Target index 3 in displayed rows.
    assert(adapter.snapshot(snapshot));
    assert(snapshot.controls[4].label[0]=='M');
    assert(std::strcmp(snapshot.controls[6].value_text,"M")==0);
    std::puts("Folder alphabet rail and M jump fixture passed");

    // Circle at the SMB root goes back to the player.
    ProviderCommand back{};
    std::snprintf(back.control_id, sizeof back.control_id, "back");
    assert(adapter.execute(back, result));
    assert(adapter.snapshot(snapshot));
    assert(snapshot.control_count == 13);
    assert(std::strcmp(snapshot.controls[12].id, "settings") == 0);
    assert(std::strcmp(snapshot.controls[0].id, "lyrics") == 0);
    assert(std::strcmp(snapshot.controls[9].id, "browse-smb") == 0);

    // Square while a list is still loading: the late page must not reopen it.
    assert(adapter.execute(category, result));
    std::snprintf(back.control_id, sizeof back.control_id, "now-playing");
    assert(adapter.execute(back, result));
    adapter.update(4000);
    assert(fixture.browse_requests == 3);
    assert(adapter.consume_selection_hint() == -1);
    assert(adapter.snapshot(snapshot));
    assert(std::strcmp(snapshot.controls[0].id, "lyrics") == 0);

    // Settings: save, then read back without the password.
    ipc::ShareSettings draft{}, seen{};
    draft.enabled = 1;
    std::snprintf(draft.host, sizeof draft.host, "nas");
    std::snprintf(draft.password, sizeof draft.password, "secret");
    adapter.share_save(draft);
    assert(adapter.share_settings(seen) && seen.state == ipc::ShareState::Connecting);
    adapter.update(5000);
    assert(!std::strcmp(fixture.saved.password, "secret"));
    assert(adapter.share_settings(seen));
    assert(seen.has_password && !seen.password[0] && !std::strcmp(seen.host, "nas"));
    assert(!adapter.share_off());

    std::puts("Music browser back-to-player regression passed");
    return 0;
}
