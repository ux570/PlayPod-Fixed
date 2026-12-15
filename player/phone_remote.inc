// SPDX-License-Identifier: AGPL-3.0-or-later
// Phone remote: a small LAN web page that controls this player. Included by
// musicd.cpp inside its anonymous namespace, after the command code it reuses.
//
//  - Runs on its own thread, so a slow phone never delays VMT1 or the audio.
//  - Only private/loopback peers are accepted, and every /api call needs the
//    key that is in the QR code (after '#', so browsers never send it in a URL).
//  - Optional: if it cannot start, the player works exactly as before.

constexpr std::size_t kPhoneRequestMax=8192,kPhonePictureMax=8u*1024u*1024u,kPhoneUploadMax=150u*1024u*1024u;
constexpr unsigned kPhonePage=60;
char g_phone_key[17]{};

bool load_phone_key(){
    char path[320];std::snprintf(path,sizeof path,"%s/phone.key",g_runtime_root);
    char key[17]{};
    int fd=::open(path,O_RDONLY|O_NOFOLLOW);
    if(fd>=0){
        const bool ok=::read(fd,key,16)==16&&std::strspn(key,"0123456789abcdef")==16;::close(fd);
        if(ok){std::memcpy(g_phone_key,key,sizeof key);return true;}
        (void)::unlink(path);
    }
    std::uint8_t raw[8];::arc4random_buf(raw,sizeof raw);
    for(unsigned i=0;i<8;i++)std::snprintf(key+i*2,3,"%02x",raw[i]);
    fd=::open(path,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,0600);if(fd<0)return false;
    const bool ok=write_file_all(fd,key,16);
    if(::close(fd)!=0||!ok){(void)::unlink(path);return false;}
    std::memcpy(g_phone_key,key,sizeof key);return true;
}
bool phone_write_file(const char* path,const std::string& data){
    char part[400];std::snprintf(part,sizeof part,"%s.part",path);
    FILE* file=std::fopen(part,"wb");if(!file)return false;
    const bool written=std::fwrite(data.data(),1,data.size(),file)==data.size();
    if(std::fclose(file)!=0||!written||std::rename(part,path)!=0){(void)::unlink(part);return false;}
    (void)::chmod(path,0644);return true;
}
// The PS5's LAN address: connecting a UDP socket picks the route and sends nothing.
bool phone_lan_ip(char out[16]){
    const int fd=::socket(AF_INET,SOCK_DGRAM,0);if(fd<0)return false;
    sockaddr_in to{};to.sin_family=AF_INET;to.sin_port=htons(9);(void)::inet_pton(AF_INET,"192.0.2.1",&to.sin_addr);
    sockaddr_in mine{};socklen_t size=sizeof mine;
    const bool ok=::connect(fd,reinterpret_cast<sockaddr*>(&to),sizeof to)==0&&
        ::getsockname(fd,reinterpret_cast<sockaddr*>(&mine),&size)==0&&mine.sin_addr.s_addr!=0&&
        ::inet_ntop(AF_INET,&mine.sin_addr,out,16);
    ::close(fd);return ok;
}
// Publishes <runtime>/art/phone.txt (address, then QR picture) for the card.
void phone_announce(char last[16]){
    char ip[16]{};if(!phone_lan_ip(ip))ip[0]=0;
    if(!std::strcmp(ip,last))return;
    std::snprintf(last,16,"%s",ip);
    char dir[320],info[340];std::snprintf(dir,sizeof dir,"%s/art",g_runtime_root);(void)::mkdir(dir,0755);
    std::snprintf(info,sizeof info,"%s/phone.txt",dir);
    if(!ip[0]){(void)::unlink(info);log_line("phone remote: no network address");return;}
    char address[48],url[80],picture[360];
    std::snprintf(address,sizeof address,"http://%s:%u",ip,unsigned(g_phone_port));
    std::snprintf(url,sizeof url,"%s/#%s",address,g_phone_key);
    std::snprintf(picture,sizeof picture,"%s/phone-%08x.png",dir,track_hash(url));
    vintendo::qr::Code code;
    if(!vintendo::qr::encode(url,code)||!phone_write_file(picture,vintendo::qr::png(code))||
       !phone_write_file(info,std::string(address)+"\n"+picture+"\n")){
        (void)::unlink(info);last[0]=0;log_line("phone remote: QR picture failed");return;}
    char line[128];std::snprintf(line,sizeof line,"phone remote ready at %s",address);log_line(line);
}
bool phone_peer_allowed(const sockaddr_in& peer){
    const std::uint32_t a=ntohl(peer.sin_addr.s_addr);
    return (a>>24)==127||(a>>24)==10||(a>>20)==0xAC1||(a>>16)==0xC0A8||(a>>16)==0xA9FE;
}

// ---- JSON / HTTP helpers ----
void json_text(std::string& out,const char* value){
    out.push_back('"');
    for(const char* s=value;*s;++s){
        const unsigned char c=static_cast<unsigned char>(*s);
        if(c=='"'||c=='\\'){out.push_back('\\');out.push_back(*s);}
        else if(c<0x20){char code[8];std::snprintf(code,sizeof code,"\\u%04x",c);out+=code;}
        else out.push_back(*s);
    }
    out.push_back('"');
}
void json_field(std::string& out,const char* name,const char* value){
    out+=out.empty()||out.back()=='{'?"\"":",\"";out+=name;out+="\":";json_text(out,value);
}
void json_field(std::string& out,const char* name,std::uint64_t value){
    out+=out.empty()||out.back()=='{'?"\"":",\"";out+=name;out+="\":";out+=std::to_string(value);
}
int hex_value(char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;}
std::string phone_param(const std::string& query,const char* name){
    const std::string want=std::string(name)+"=";
    for(std::size_t at=0;at<query.size();){
        std::size_t end=query.find('&',at);if(end==std::string::npos)end=query.size();
        if(query.compare(at,want.size(),want)==0){
            std::string out;
            for(std::size_t i=at+want.size();i<end;i++){
                if(query[i]=='%'&&i+2<end&&hex_value(query[i+1])>=0&&hex_value(query[i+2])>=0){
                    const char c=static_cast<char>(hex_value(query[i+1])*16+hex_value(query[i+2]));i+=2;
                    if(c)out.push_back(c);
                }else out.push_back(query[i]=='+'?' ':query[i]);
            }
            return out;
        }
        at=end+1;
    }
    return {};
}
void phone_reply(int fd,const char* status,const char* type,const std::string& body){
    char head[640];
    const int n=std::snprintf(head,sizeof head,
        "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\n"
        "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; "
        "connect-src 'self'; img-src blob: data:\r\nConnection: close\r\n\r\n",status,type,body.size());
    if(n>0&&std::size_t(n)<sizeof head&&write_all(fd,head,std::size_t(n)))(void)write_all(fd,body.data(),body.size());
    (void)::shutdown(fd,SHUT_WR);
}
void phone_json(int fd,const std::string& body){phone_reply(fd,"200 OK","application/json; charset=utf-8",body);}
void phone_fail(int fd,const char* status,const char* message){
    std::string body="{";json_field(body,"error",message);body+="}";
    phone_reply(fd,status,"application/json; charset=utf-8",body);
}
void phone_picture(int fd,const char* path){
    struct stat st{};std::string data;bool png=false;
    const int in=::open(path,O_RDONLY);
    if(in>=0&&::fstat(in,&st)==0&&S_ISREG(st.st_mode)&&st.st_size>0&&std::size_t(st.st_size)<=kPhonePictureMax){
        data.resize(std::size_t(st.st_size));std::size_t got=0;
        while(got<data.size()){const ssize_t n=::read(in,&data[got],data.size()-got);if(n<=0)break;got+=std::size_t(n);}
        data.resize(got);
    }
    if(in>=0)::close(in);
    if(data.empty()||!vintendo::music::art::picture_magic(reinterpret_cast<const std::uint8_t*>(data.data()),data.size(),&png)){
        phone_fail(fd,"404 Not Found","No picture");return;}
    phone_reply(fd,"200 OK",png?"image/png":"image/jpeg",data);
}

// ---- API ----
void phone_status(int fd){
    ipc::Status s{};pthread_mutex_lock(&g_mutex);s=g_status;pthread_mutex_unlock(&g_mutex);
    static constexpr const char* states[]{"unavailable","stopped","loading","playing","paused","error"};
    const auto state=static_cast<unsigned>(s.playback);
    std::string out="{";
    json_field(out,"state",states[state<6?state:0]);
    json_field(out,"id",s.track_id);json_field(out,"title",s.title);json_field(out,"artist",s.artist);json_field(out,"album",s.album);
    json_field(out,"error",s.error);json_field(out,"line",s.lyric_line);json_field(out,"prev",s.lyric_previous);json_field(out,"next",s.lyric_next);
    json_field(out,"pos",s.position_ms);json_field(out,"dur",s.duration_ms);
    json_field(out,"vol",s.independent_volume);json_field(out,"shuffle",s.shuffle);
    json_field(out,"repeat",static_cast<unsigned>(s.repeat));json_field(out,"lyrics",static_cast<unsigned>(s.lyrics_state));
    char cover[12]{};if(s.artwork_path[0])std::snprintf(cover,sizeof cover,"%08x",track_hash(s.artwork_path));
    json_field(out,"cover",cover);json_field(out,"queue",s.queue_count);json_field(out,"rev",s.library_revision);
    json_field(out,"total_sec",g_total_play_sec.load(std::memory_order_relaxed));out+="}";phone_json(fd,out);
}
void phone_result(int fd,const ipc::Result& result){
    if(result.code){phone_fail(fd,"409 Conflict",result.message);return;}
    phone_json(fd,"{\"ok\":1}");
}
void phone_command(int fd,const std::string& query){
    const std::string op=phone_param(query,"op");
    const unsigned long long value=std::strtoull(phone_param(query,"v").c_str(),nullptr,10);
    ipc::Request payload{};payload.value=static_cast<std::uint32_t>(value>0xffffffffULL?0xffffffffULL:value);
    ipc::Operation operation;
    if(op=="play")operation=ipc::Operation::Play;
    else if(op=="pause")operation=ipc::Operation::Pause;
    else if(op=="next")operation=ipc::Operation::Next;
    else if(op=="previous")operation=ipc::Operation::Previous;
    else if(op=="volume")operation=ipc::Operation::SetVolume;
    else if(op=="shuffle")operation=ipc::Operation::SetShuffle;
    else if(op=="repeat")operation=ipc::Operation::SetRepeat;
    else if(op=="refresh")operation=ipc::Operation::RefreshLibrary;
    else if(op=="seek"){operation=ipc::Operation::Seek;payload.position_ms=value>86400000ULL?86400000ULL:value;}
    else{phone_fail(fd,"400 Bad Request","Unknown command");return;}
    phone_result(fd,apply_command(operation,payload));
}
// One folder listing is kept so scrolling and playing do not re-read the share.
struct PhoneFolder { bool valid=false;std::string path;std::uint64_t at_ms=0;
    std::vector<SmbBrowseEntry> entries;std::vector<LibraryTrack> tracks; };
bool phone_folder(PhoneFolder& cache,const std::string& path,std::uint64_t max_age_ms){
    if(cache.valid&&cache.path==path&&mono_ms()-cache.at_ms<max_age_ms)return true;
    cache=PhoneFolder{};
    if(!list_smb_folder(path.c_str(),path.size(),cache.entries,cache.tracks))return false;
    cache.valid=true;cache.path=path;cache.at_ms=mono_ms();return true;
}
void phone_browse(int fd,const std::string& query,PhoneFolder& cache){
    const std::string kind=phone_param(query,"kind"),q=phone_param(query,"q"),filter=phone_param(query,"f");
    const unsigned long page=std::strtoul(phone_param(query,"page").c_str(),nullptr,10);
    if(q.size()>=256||page>100000){phone_fail(fd,"400 Bad Request","Bad request");return;}
    std::string out="{";
    if(kind=="folders"){
        // Page 0 re-reads the share; later pages continue the same listing.
        if(!phone_folder(cache,q,page||!filter.empty()?120000:3000)){phone_fail(fd,"502 Bad Gateway","The music share did not answer");return;}
        std::vector<const SmbBrowseEntry*> shown;
        for(const auto& e:cache.entries)if(text_matches(e.title,filter.c_str()))shown.push_back(&e);
        json_field(out,"total",shown.size());out+=",\"items\":[";
        std::vector<std::string> wanted;
        const std::size_t start=std::size_t(page)*kPhonePage;
        for(std::size_t i=start;i<shown.size()&&i<start+kPhonePage;i++){
            const auto& e=*shown[i];
            if(i>start)out+=",";
            out+="{";json_field(out,"t",e.folder?e.title:e.track.title);
            if(e.folder){
                const auto key=ipc::folder_art_key(e.path);
                char art[20];std::snprintf(art,sizeof art,"%016llx",static_cast<unsigned long long>(key));
                json_field(out,"q",e.path);json_field(out,"art",art);
                if(!folder_art_cached(key))wanted.emplace_back(e.path);
            }else{json_field(out,"id",e.track.id);json_field(out,"s",e.track.artist);}
            out+="}";
        }
        out+="]";
        json_field(out,"more",std::uint64_t(start+kPhonePage<shown.size()));out+="}";
        queue_folder_art(wanted,false);
        phone_json(fd,out);return;
    }
    ipc::Header request{};ipc::Request payload{};ipc::Page result{};
    ipc::Operation op=kind=="artists"?ipc::Operation::BrowseArtists:kind=="albums"?ipc::Operation::BrowseAlbums:
        kind=="playlists"?ipc::Operation::BrowsePlaylists:ipc::Operation::BrowseTracks;
    request.operation=static_cast<std::uint16_t>(op);payload.page=static_cast<std::uint32_t>(page);
    std::snprintf(payload.query,sizeof payload.query,"%s",(q.empty()?filter:q).c_str());
    make_browse_page(request,payload,result);
    json_field(out,"total",result.header.total);out+=",\"items\":[";
    for(unsigned i=0;i<result.header.count;i++){
        const auto& item=result.items[i];if(i)out+=",";
        out+="{";json_field(out,"t",item.title);json_field(out,"s",item.subtitle);
        if(op==ipc::Operation::BrowseTracks)json_field(out,"id",item.id);
        else if(op==ipc::Operation::BrowsePlaylists)json_field(out,"q",(std::string("p:")+item.id).c_str());
        else json_field(out,"q",item.title);
        out+="}";
    }
    out+="]";
    json_field(out,"more",std::uint64_t(result.header.offset+result.header.count<result.header.total&&result.header.count));
    out+="}";phone_json(fd,out);
}
void phone_delete(int fd,const std::string& query){
    const std::string id=phone_param(query,"id");
    ipc::Request payload{};
    if(id.empty()||id.size()>=sizeof payload.item_id){phone_fail(fd,"400 Bad Request","Bad track");return;}
    std::snprintf(payload.item_id,sizeof payload.item_id,"%s",id.c_str());
    phone_result(fd,apply_command(ipc::Operation::DeleteTrack,payload));
}
void phone_mkdir(int fd,const std::string& query){
    std::string name=phone_param(query,"name");
    while(!name.empty()&&(name.front()=='/'||name.front()==' '))name.erase(name.begin());
    while(!name.empty()&&(name.back()=='/'||name.back()==' '))name.pop_back();
    if(name.empty()||name.size()>160||!safe_relative_path(name.c_str(),name.size())){
        phone_fail(fd,"400 Bad Request","文件夹名称无效");return;
    }
    for(std::size_t i=0;i<name.size();++i)if(static_cast<unsigned char>(name[i])<32||name[i]=='\\'){
        phone_fail(fd,"400 Bad Request","文件夹名称包含非法字符");return;
    }
    const char* base=g_library_root[0]?g_library_root:"/data/vintendo-music/library";
    const std::string full=std::string(base)+"/"+name;
    if(!ensure_dir_recursive(full.c_str())){phone_fail(fd,"500 Internal Server Error","创建文件夹失败");return;}
    pthread_mutex_lock(&g_mutex);g_library_refresh_pending=true;pthread_cond_broadcast(&g_changed);pthread_mutex_unlock(&g_mutex);
    phone_json(fd,"{\"ok\":1}");
}
void phone_play(int fd,const std::string& query,PhoneFolder& cache){
    const std::string q=phone_param(query,"q"),id=phone_param(query,"id");
    ipc::Result result{};
    if(phone_param(query,"kind")=="folders"){
        if(q.size()>=256||!phone_folder(cache,q,600000)){phone_fail(fd,"502 Bad Gateway","The music share did not answer");return;}
        if(cache.tracks.empty()){phone_fail(fd,"409 Conflict","No tracks in this folder");return;}
        pthread_mutex_lock(&g_mutex);
        result.code=queue_folder_tracks(cache.tracks,id.empty()?cache.tracks[0].id:id.c_str());
        pthread_cond_broadcast(&g_changed);pthread_mutex_unlock(&g_mutex);
        std::snprintf(result.message,sizeof result.message,"Track was not found");
    }else{
        ipc::Request payload{};
        if(id.empty()||id.size()>=sizeof payload.item_id){phone_fail(fd,"400 Bad Request","Bad track");return;}
        std::snprintf(payload.item_id,sizeof payload.item_id,"%s",id.c_str());
        if(q.compare(0,2,"p:")==0)std::snprintf(payload.query,sizeof payload.query,"%s",q.c_str());
        result=apply_command(ipc::Operation::PlayTrack,payload);
    }
    phone_result(fd,result);
}
bool phone_authorized(const std::string& head){
    static constexpr char name[]="\r\nx-vintendo-key:";
    for(std::size_t at=0;(at=head.find("\r\n",at))!=std::string::npos;at+=2){
        if(::strncasecmp(head.c_str()+at,name,sizeof name-1))continue;
        std::size_t v=at+sizeof name-1;while(v<head.size()&&head[v]==' ')++v;
        unsigned diff=0;
        for(unsigned i=0;i<16;i++)diff|=static_cast<unsigned char>(v+i<head.size()?head[v+i]:0)^static_cast<unsigned char>(g_phone_key[i]);
        return diff==0&&head.compare(v+16,2,"\r\n")==0;
    }
    return false;
}
void phone_handle(int fd,const std::string& head,PhoneFolder& cache){
    const std::size_t a=head.find(' '),b=a==std::string::npos?a:head.find(' ',a+1);
    if(b==std::string::npos||b>head.find("\r\n")){phone_fail(fd,"400 Bad Request","Bad request");return;}
    const std::string method=head.substr(0,a),target=head.substr(a+1,b-a-1);
    const std::size_t mark=target.find('?');
    const std::string path=target.substr(0,mark),query=mark==std::string::npos?std::string():target.substr(mark+1);
    const bool get=method=="GET",post=method=="POST";
    if(get&&path=="/"){phone_reply(fd,"200 OK","text/html; charset=utf-8",kPhoneHtml);return;}
    if(path.compare(0,5,"/api/")){phone_fail(fd,"404 Not Found","Not found");return;}
    if(!phone_authorized(head)){phone_fail(fd,"401 Unauthorized","Scan the QR code on the TV");return;}
    if(get&&path=="/api/status")phone_status(fd);
    else if(get&&path=="/api/browse")phone_browse(fd,query,cache);
    else if(get&&path=="/api/cover"){
        char art[sizeof g_status.artwork_path]{};
        pthread_mutex_lock(&g_mutex);std::snprintf(art,sizeof art,"%s",g_status.artwork_path);pthread_mutex_unlock(&g_mutex);
        phone_picture(fd,art);
    }else if(get&&path.compare(0,9,"/api/art/")==0&&path.size()==25&&path.find_first_not_of("0123456789abcdef",9)==std::string::npos){
        const std::uint64_t key=std::strtoull(path.c_str()+9,nullptr,16);char file[384];struct stat st{};
        folder_art_file(key,false,file,sizeof file);
        if(::stat(file,&st)!=0)folder_art_file(key,true,file,sizeof file);
        phone_picture(fd,file);
    }else if(post&&path=="/api/cmd")phone_command(fd,query);
    else if(post&&path=="/api/play")phone_play(fd,query,cache);
    else if(post&&path=="/api/delete")phone_delete(fd,query);
    else if(post&&path=="/api/mkdir")phone_mkdir(fd,query);
    else phone_fail(fd,"404 Not Found","Not found");
}

struct PhoneConn {
    int fd=-1;std::uint64_t opened_ms=0;std::string in;
    bool uploading=false;int upload_fd=-1;std::size_t upload_remaining=0;
    std::string upload_part,upload_dest;
};
bool phone_content_length(const std::string& head,std::size_t& out){
    static constexpr char name[]="\r\ncontent-length:";
    for(std::size_t at=0;(at=head.find("\r\n",at))!=std::string::npos;at+=2){
        if(::strncasecmp(head.c_str()+at,name,sizeof name-1))continue;
        std::size_t v=at+sizeof name-1;while(v<head.size()&&(head[v]==' '||head[v]=='\t'))++v;
        char* end=nullptr;const unsigned long long len=std::strtoull(head.c_str()+v,&end,10);
        if(!end||end==head.c_str()+v)return false;
        while(*end==' '||*end=='\t')++end;
        if(end[0]!='\r'||end[1]!='\n')return false;
        out=static_cast<std::size_t>(len);return true;
    }
    return false;
}
bool phone_upload_allowed_ext(const std::string& name){
    const std::size_t dot=name.rfind('.');
    if(dot==std::string::npos||dot==0||dot+1>=name.size())return false;
    const char* ext=name.c_str()+dot;
    return !::strcasecmp(ext,".mp3")||!::strcasecmp(ext,".flac")||!::strcasecmp(ext,".wav")||
           !::strcasecmp(ext,".ogg")||!::strcasecmp(ext,".lrc");
}
bool phone_ensure_dir(const char* dir){
    char path[512];std::snprintf(path,sizeof path,"%s",dir);
    for(char* p=path+1;*p;++p){
        if(*p=='/'){*p=0;if(::mkdir(path,0755)&&errno!=EEXIST)return false;*p='/';}
    }
    return ::mkdir(path,0755)==0||errno==EEXIST;
}
void phone_upload_abort(PhoneConn& c){
    if(c.upload_fd>=0){::close(c.upload_fd);c.upload_fd=-1;}
    if(!c.upload_part.empty()){(void)::unlink(c.upload_part.c_str());c.upload_part.clear();}
    c.upload_dest.clear();c.uploading=false;c.upload_remaining=0;
}
bool phone_upload_finish(PhoneConn& c){
    const int fd=c.upload_fd;c.upload_fd=-1;
    const bool closed=fd>=0&&::close(fd)==0;
    const bool moved=closed&&::rename(c.upload_part.c_str(),c.upload_dest.c_str())==0;
    if(!moved){
        if(!c.upload_part.empty())(void)::unlink(c.upload_part.c_str());
        c.uploading=false;c.upload_part.clear();c.upload_dest.clear();
        phone_fail(c.fd,"500 Internal Server Error","保存文件失败");return true;
    }
    (void)::chmod(c.upload_dest.c_str(),0644);
    c.uploading=false;c.upload_part.clear();c.upload_dest.clear();
    pthread_mutex_lock(&g_mutex);g_library_refresh_pending=true;pthread_cond_broadcast(&g_changed);pthread_mutex_unlock(&g_mutex);
    phone_json(c.fd,"{\"ok\":1}");
    return true;
}
bool phone_upload_write(PhoneConn& c,const char* data,std::size_t n){
    const std::size_t take=n<c.upload_remaining?n:c.upload_remaining;
    if(take&&!write_file_all(c.upload_fd,data,take)){
        phone_upload_abort(c);phone_fail(c.fd,"500 Internal Server Error","写入文件失败，存储空间可能已满");return true;
    }
    c.upload_remaining-=take;c.opened_ms=mono_ms();
    if(c.upload_remaining==0)return phone_upload_finish(c);
    return false;
}
// Returns true if the request was handled immediately (done), false if streaming upload continues.
bool phone_try_upload(PhoneConn& c,const std::string& head,const std::string& tail){
    const std::size_t a=head.find(' '),b=a==std::string::npos?a:head.find(' ',a+1);
    if(b==std::string::npos||b>head.find("\r\n"))return false;
    const std::string method=head.substr(0,a),target=head.substr(a+1,b-a-1);
    const std::size_t mark=target.find('?');
    const std::string path=target.substr(0,mark);
    if(method!="POST"||path!="/api/upload")return false;
    if(!phone_authorized(head)){phone_fail(c.fd,"401 Unauthorized","Scan the QR code on the TV");return true;}
    const std::string query=mark==std::string::npos?std::string():target.substr(mark+1);
    std::string name=phone_param(query,"name");
    const std::size_t slash=name.find_last_of("/\\");
    if(slash!=std::string::npos)name=name.substr(slash+1);
    if(name.empty()||name.size()>180||name[0]=='.'||name.find("..")!=std::string::npos||!phone_upload_allowed_ext(name)){
        phone_fail(c.fd,"400 Bad Request","仅支持上传 MP3/FLAC/WAV/OGG/LRC 文件");return true;
    }
    std::size_t total=0;
    if(!phone_content_length(head,total)||total==0||total>kPhoneUploadMax){
        phone_fail(c.fd,"413 Payload Too Large","文件大小超出限制（最大 150MB）");return true;
    }
    const char* target_dir=g_library_root[0]?g_library_root:"/data/vintendo-music/library";
    std::string subdir=phone_param(query,"dir");
    while(!subdir.empty()&&(subdir.front()=='/'||subdir.front()==' '))subdir.erase(subdir.begin());
    while(!subdir.empty()&&(subdir.back()=='/'||subdir.back()==' '))subdir.pop_back();
    std::string dest_dir=target_dir;
    if(!subdir.empty()){
        if(subdir.size()>160||!safe_relative_path(subdir.c_str(),subdir.size())){
            phone_fail(c.fd,"400 Bad Request","目标文件夹无效");return true;
        }
        dest_dir+="/"+subdir;
    }
    if(!phone_ensure_dir(dest_dir.c_str())){phone_fail(c.fd,"500 Internal Server Error","无法创建曲库目录");return true;}
    c.upload_dest=dest_dir+"/"+name;
    c.upload_part=c.upload_dest+".part."+std::to_string(mono_ms());
    c.upload_fd=::open(c.upload_part.c_str(),O_WRONLY|O_CREAT|O_TRUNC,0644);
    if(c.upload_fd<0){c.upload_part.clear();c.upload_dest.clear();phone_fail(c.fd,"500 Internal Server Error","无法创建目标文件");return true;}
    c.uploading=true;c.upload_remaining=total;c.opened_ms=mono_ms();
    return phone_upload_write(c,tail.data(),tail.size());
}
int phone_listen(){
    const int fd=::socket(AF_INET,SOCK_STREAM,0);if(fd<0)return -1;
    int yes=1;(void)::setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof yes);
    sockaddr_in address{};address.sin_family=AF_INET;address.sin_port=htons(g_phone_port);address.sin_addr.s_addr=htonl(INADDR_ANY);
    if(::bind(fd,reinterpret_cast<sockaddr*>(&address),sizeof address)||::listen(fd,16)){
        char line[96];std::snprintf(line,sizeof line,"phone remote: port %u unavailable errno=%d",unsigned(g_phone_port),errno);
        log_line(line);::close(fd);return -1;}
    return fd;
}
void* phone_main(void*){
    if(!load_phone_key()){log_line("phone remote off: key unavailable");return nullptr;}
    int listener=-1;char ip[16]{"-"};
    std::uint64_t next_listen=0,next_announce=0;
    std::vector<PhoneConn> conns;PhoneFolder cache;std::vector<char> buffer(32768);
    while(!g_stop.load(std::memory_order_acquire)){
        const std::uint64_t now=mono_ms();
        if(listener<0&&now>=next_listen){next_listen=now+5000;listener=phone_listen();}
        if(listener>=0&&now>=next_announce){next_announce=now+10000;phone_announce(ip);}
        std::vector<pollfd> events;
        for(const auto& c:conns)events.push_back({c.fd,POLLIN,0});
        if(listener>=0)events.push_back({listener,POLLIN,0});
        if(events.empty()){timespec nap{0,200000000};(void)::nanosleep(&nap,nullptr);continue;}
        const int ready=::poll(events.data(),static_cast<nfds_t>(events.size()),200);
        if(ready<0&&errno!=EINTR){timespec nap{0,200000000};(void)::nanosleep(&nap,nullptr);}
        const std::size_t existing=conns.size();
        for(std::size_t i=0;i<existing;i++){
            auto& c=conns[i];bool done=mono_ms()-c.opened_ms>(c.uploading?30000ULL:10000ULL);
            if(ready>0&&events[i].revents){
                const ssize_t n=::recv(c.fd,buffer.data(),buffer.size(),MSG_DONTWAIT);
                if(n>0){
                    if(c.uploading){
                        done=phone_upload_write(c,buffer.data(),std::size_t(n));
                    }else{
                        c.in.append(buffer.data(),std::size_t(n));
                        const std::size_t end=c.in.find("\r\n\r\n");
                        if(end!=std::string::npos){
                            std::string tail=c.in.substr(end+4);
                            c.in.resize(end+4);
                            if(c.in.compare(0,16,"POST /api/upload")==0)done=phone_try_upload(c,c.in,tail);
                            else{phone_handle(c.fd,c.in,cache);done=true;}
                        }else if(c.in.size()>kPhoneRequestMax)done=true;
                    }
                }else if(n==0||(errno!=EAGAIN&&errno!=EWOULDBLOCK&&errno!=EINTR))done=true;
            }
            if(done){if(c.uploading)phone_upload_abort(c);::close(c.fd);c.fd=-1;}
        }
        conns.erase(std::remove_if(conns.begin(),conns.end(),[](const PhoneConn& c){return c.fd<0;}),conns.end());
        if(listener>=0&&ready>0&&events.back().revents){
            if(events.back().revents&(POLLERR|POLLHUP|POLLNVAL)){::close(listener);listener=-1;continue;}
            sockaddr_in peer{};socklen_t size=sizeof peer;
            const int fd=::accept(listener,reinterpret_cast<sockaddr*>(&peer),&size);
            if(fd>=0){
                if(conns.size()>=24||!phone_peer_allowed(peer))::close(fd);
                else{
                    timeval timeout{3,0};(void)::setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof timeout);
                    int one=1;(void)::setsockopt(fd,IPPROTO_TCP,TCP_NODELAY,&one,sizeof one);
#ifdef SO_NOSIGPIPE
                    (void)::setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&one,sizeof one);
#endif
                    PhoneConn nc{};nc.fd=fd;nc.opened_ms=mono_ms();
                    conns.push_back(std::move(nc));
                }
            }else if(errno==EBADF||errno==EINVAL||errno==ENOTSOCK){::close(listener);listener=-1;}
        }
    }
    for(auto& c:conns){if(c.uploading)phone_upload_abort(c);::close(c.fd);}
    if(listener>=0)::close(listener);
    char info[340];std::snprintf(info,sizeof info,"%s/art/phone.txt",g_runtime_root);(void)::unlink(info);
    return nullptr;
}
