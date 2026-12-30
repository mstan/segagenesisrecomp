/* Shared, manifest-backed controls for statically linked title hooks. */
#include "preloaded_mods.h"
#if GENESIS_PRELOADED_MODS
#include "app_config.h"
#include "../recompiler/src/toml.h"
#include <SDL.h>
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#if __has_include("genesis_preloaded_catalog.h")
#include "genesis_preloaded_catalog.h"
#else
static const char *const genesis_preloaded_manifests[] = {nullptr};
#endif
#if RECOMP_LAUNCHER
#include "recomp_launcher.h"
#endif

namespace {
struct Choice {std::string value,label;};
struct Option {
    std::string id,label,description,group,type,value,initial;
    int64_t minimum=0,maximum=1,step=1;
    std::vector<Choice> choices;
};
struct Feature {
    std::string id,name,description,group,status,config_error;
    bool enabled=false,saved=false,hidden=false;
    // Names a trusted plugin this executable was built without.
    bool plugin_missing=false;
    int channel=0;
    std::vector<Option> options;
    std::vector<std::string> plugins;
};
struct Migration {
    std::string feature,file,enabled_key,section;
    std::map<std::string,std::string> options;
};
struct Package {
    std::string id,version,name,author,description,license,source_name,source_url;
    // Directory of manifest.toml; empty when the package is not a plain directory.
    std::string root;
    std::vector<std::string> hashes;
    std::vector<Feature> features;
    std::vector<Migration> migrations;
};
using Ini=std::map<std::string,std::map<std::string,std::string>>;
std::vector<Package> packages;
// Trusted plugins linked into this executable (genesis_preloaded_mod_register_plugin).
std::vector<std::string> provided_plugins;
std::mutex mutex;
std::string settings_path,image_hash,catalog_error,edit_error;
// Shared-file sections no loaded feature claims (another program of the same
// title, or a package this build does not bundle), written back verbatim.
Ini kept;
bool initialized=false;
const std::string preloaded_prefix="mods.preloaded/";
constexpr size_t kept_sections=256,kept_keys=64,kept_text=1024;

std::string text(toml_table_t *t,const char *key,const std::string &fallback={})
{
    if(!t)return fallback;
    auto v=toml_string_in(t,key);
    if(!v.ok)return fallback;
    std::string result=v.u.s;free(v.u.s);return result;
}
bool boolean(toml_table_t *t,const char *key,bool fallback=false)
{if(!t)return fallback;auto v=toml_bool_in(t,key);return v.ok?v.u.b!=0:fallback;}
int64_t integer(toml_table_t *t,const char *key,int64_t fallback)
{if(!t)return fallback;auto v=toml_int_in(t,key);return v.ok?v.u.i:fallback;}
int array_size(toml_array_t *a){return a?toml_array_nelem(a):0;}
bool id(const std::string &s)
{
    return !s.empty()&&s.size()<96&&std::all_of(s.begin(),s.end(),[](unsigned char c){
        return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='_'||c=='-';
    });
}
bool hash(const std::string &s)
{return s.size()==64&&std::all_of(s.begin(),s.end(),[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');});}
bool truth(const std::string &s,bool &out)
{
    if(s=="true"||s=="1"){out=true;return true;}
    if(s=="false"||s=="0"){out=false;return true;}
    return false;
}
std::string trim(std::string s)
{
    auto first=s.find_first_not_of(" \t\r\n");
    if(first==std::string::npos)return {};
    return s.substr(first,s.find_last_not_of(" \t\r\n")-first+1);
}
std::string unquote(const std::string &s)
{
    if(s.empty()||s[0]!='"')return s;
    char *out=nullptr;if(toml_rtos(s.c_str(),&out))return {};
    std::string value=out;free(out);return value;
}
std::string quote(const std::string &s)
{
    std::string out="\"";
    for(char c:s){if(c=='\\'||c=='"')out+='\\';out+=c;}
    return out+'"';
}
bool valid_value(const Option &o,const std::string &value)
{
    if(value.size()>=256||value.find_first_of("\r\n")!=std::string::npos)return false;
    if(o.type=="choice")return std::any_of(o.choices.begin(),o.choices.end(),[&](const Choice &c){return c.value==value;});
    if(o.type=="boolean"){bool b;return truth(value,b);}
    if(o.type=="integer"){
        char *end;errno=0;long long n=strtoll(value.c_str(),&end,10);
        return !value.empty()&&!errno&&!*end&&n>=o.minimum&&n<=o.maximum&&
            (uint64_t(n)-uint64_t(o.minimum))%uint64_t(o.step)==0;
    }
    return false;
}
Package *package(const char *name)
{if(name)for(auto &p:packages)if(p.id==name)return &p;return nullptr;}
Feature *feature(Package *p,const char *name)
{if(p&&name)for(auto &f:p->features)if(f.id==name)return &f;return nullptr;}
Option *option(Feature *f,const char *name)
{if(f&&name)for(auto &o:f->options)if(o.id==name)return &o;return nullptr;}
bool compatible(const Package &p)
{return !image_hash.empty()&&std::find(p.hashes.begin(),p.hashes.end(),image_hash)!=p.hashes.end();}

/* Same INI vocabulary as the common settings file. Used for generic shared
 * selections and one-time package-declared legacy migrations, not new files.
 * raw receives preloaded sections' values as written (comment removed, still
 * quoted), so rewriting them reproduces the same parse. */
bool read_ini(const std::filesystem::path &path,Ini &out,Ini *raw=nullptr)
{
    auto utf8=path.u8string();
    SDL_RWops *file=SDL_RWFromFile(reinterpret_cast<const char *>(utf8.c_str()),"rb");
    if(!file)return false;
    Sint64 size=SDL_RWsize(file);
    if(size<0||size>1024*1024){SDL_RWclose(file);return false;}
    std::string contents(size_t(size),'\0');
    bool ok=SDL_RWread(file,contents.data(),1,contents.size())==contents.size();
    SDL_RWclose(file);if(!ok)return false;
    std::string section;size_t at=0;
    while(at<contents.size()){
        size_t end=contents.find('\n',at);if(end==std::string::npos)end=contents.size();
        std::string line=trim(contents.substr(at,end-at));at=end+1;
        if(line.empty()||line[0]=='#'||line[0]==';')continue;
        bool quoted=false,escaped=false;
        for(size_t i=0;i<line.size();++i){
            char c=line[i];if(escaped){escaped=false;continue;}
            if(quoted&&c=='\\'){escaped=true;continue;}
            if(c=='"')quoted=!quoted;
            else if(!quoted&&(c=='#'||c==';')){line=trim(line.substr(0,i));break;}
        }
        if(line.front()=='['&&line.back()==']'){section=trim(line.substr(1,line.size()-2));continue;}
        size_t split=line.find('=');if(split==std::string::npos)continue;
        std::string key=trim(line.substr(0,split)),value=trim(line.substr(split+1));
        if(raw&&section.compare(0,preloaded_prefix.size(),preloaded_prefix)==0)(*raw)[section][key]=value;
        out[section][key]=unquote(value);
    }
    return true;
}
std::string section(const Package &p,const Feature &f)
{return preloaded_prefix+p.id+"/"+f.id;}
// Bounded, because the shared file is user-editable.
void keep_unclaimed(const Ini &raw)
{
    kept.clear();
    for(const auto &s:raw){
        if(kept.size()>=kept_sections)break;
        if(s.first.size()>kept_text)continue;
        bool claimed=false;
        for(const auto &p:packages)for(const auto &f:p.features)claimed|=section(p,f)==s.first;
        if(claimed)continue;
        auto &out=kept[s.first];
        for(const auto &v:s.second){
            if(out.size()>=kept_keys)break;
            if(!v.first.empty()&&v.first.size()<=kept_text&&v.second.size()<=kept_text)out.insert(v);
        }
        if(out.empty())kept.erase(s.first);
    }
}
void load_feature(Feature &f,const std::map<std::string,std::string> &values,
                  const std::string &enabled_key,const std::map<std::string,std::string> *mapping=nullptr)
{
    bool invalid=false;
    auto on=values.find(enabled_key);
    if(on!=values.end()&&!truth(on->second,f.enabled))invalid=true;
    for(auto &o:f.options){
        std::string key=o.id;
        if(mapping){auto m=mapping->find(o.id);if(m==mapping->end())continue;key=m->second;}
        auto v=values.find(key);if(v==values.end())continue;
        if(valid_value(o,v->second))o.value=v->second;else invalid=true;
    }
    if(invalid){f.enabled=false;f.config_error="The saved mod choice is unavailable. Choose an option again.";}
    f.saved=true;
}

bool newer(const std::string &a,const std::string &b)
{
    // Numeric dotted versions, then a stable version over its preview.
    size_t ai=0,bi=0;
    for(int part=0;part<3;++part){
        uint64_t av=0,bv=0;
        while(ai<a.size()&&a[ai]>='0'&&a[ai]<='9')av=av*10+unsigned(a[ai++]-'0');
        while(bi<b.size()&&b[bi]>='0'&&b[bi]<='9')bv=bv*10+unsigned(b[bi++]-'0');
        if(av!=bv)return av>bv;
        if(ai<a.size()&&a[ai]=='.')++ai;
        if(bi<b.size()&&b[bi]=='.')++bi;
    }
    if(ai==a.size()||bi==b.size())return ai==a.size()&&bi!=b.size();
    return a.substr(ai)>b.substr(bi);
}

bool manifest(const char *relative,const char *game)
{
    char *base=SDL_GetBasePath();std::string directory=base?base:"./";SDL_free(base);
    std::string opened=directory+relative;
    SDL_RWops *file=SDL_RWFromFile(opened.c_str(),"rb");
#ifdef __APPLE__
    if(!file){opened=directory+"../Resources/"+relative;file=SDL_RWFromFile(opened.c_str(),"rb");}
#endif
#ifdef __ANDROID__
    // SDL reads APK assets; the compile-time path index needs no directory scan.
    if(!file){opened.clear();file=SDL_RWFromFile(relative,"rb");}
#endif
    if(!file)return false;
    Sint64 size=SDL_RWsize(file);if(size<=0||size>1024*1024){SDL_RWclose(file);return false;}
    std::vector<char> bytes(size_t(size)+1);
    bool ok=SDL_RWread(file,bytes.data(),1,size_t(size))==size_t(size);SDL_RWclose(file);
    if(!ok)return false;
    char error[256];toml_table_t *t=toml_parse(bytes.data(),error,sizeof error);
    if(!t)return false;
    struct Free {toml_table_t *t;~Free(){toml_free(t);}} free_table{t};
    if(integer(t,"format_version",0)!=1||text(t,"resolver","declarative")!="declarative")return false;
    Package p;p.id=text(t,"id");p.version=text(t,"version");p.name=text(t,"name");
    {auto slash=opened.find_last_of("/\\");if(slash!=std::string::npos)p.root=opened.substr(0,slash);}
    p.author=text(t,"author");p.description=text(t,"description");p.license=text(t,"license");
    p.source_name=text(t,"source_name");p.source_url=text(t,"source_url");
    if(!id(p.id)||p.version.empty()||p.version.size()>64||p.name.empty())return false;
    auto targets=toml_array_in(t,"target");
    for(int i=0;i<array_size(targets);++i){
        auto target=toml_table_at(targets,i);std::string digest=text(target,"rom_sha256");
        if(!target)return false;
        if(text(target,"game_id")==game&&hash(digest))p.hashes.push_back(digest);
    }
    if(p.hashes.empty())return true; // A multi-program title may bundle another game's package.
    auto features=toml_array_in(t,"feature");
    for(int i=0;i<array_size(features);++i){
        auto ft=toml_table_at(features,i);Feature f;
        if(!ft)return false;
        f.id=text(ft,"id");f.name=text(ft,"name");f.description=text(ft,"description");f.group=text(ft,"group","General");
        f.enabled=boolean(ft,"default_enabled");f.hidden=boolean(ft,"hidden");
        auto channel=text(ft,"channel","stable");f.channel=channel=="experimental"?1:channel=="developer"?2:0;
        if(!id(f.id)||f.name.empty()||feature(&p,f.id.c_str()))return false;
        p.features.push_back(std::move(f));
    }
    // A trusted plugin is named, never carried: the package stays data only.
    auto plugins=toml_array_in(t,"plugin");
    for(int i=0;i<array_size(plugins);++i){
        auto pt=toml_table_at(plugins,i);auto f=feature(&p,text(pt,"feature").c_str());
        std::string name=text(pt,"id");
        if(!pt||!f||!id(name))return false;
        f->plugins.push_back(name);
        if(std::find(provided_plugins.begin(),provided_plugins.end(),name)==provided_plugins.end())
            f->plugin_missing=true;
    }
    auto options=toml_array_in(t,"option");
    for(int i=0;i<array_size(options);++i){
        auto ot=toml_table_at(options,i);auto f=feature(&p,text(ot,"feature").c_str());if(!f)return false;
        Option o;o.id=text(ot,"id");o.label=text(ot,"label");o.description=text(ot,"description");o.group=text(ot,"group",f->group);o.type=text(ot,"type");
        if(!id(o.id)||o.id=="enabled"||o.label.empty()||option(f,o.id.c_str()))return false;
        if(o.type=="boolean")o.value=boolean(ot,"default")?"true":"false";
        else if(o.type=="integer"){
            o.minimum=integer(ot,"min",0);o.maximum=integer(ot,"max",1);o.step=integer(ot,"step",1);
            if(o.minimum>o.maximum||o.step<=0)return false;
            o.value=std::to_string(integer(ot,"default",o.minimum));
        }else o.value=text(ot,"default");
        auto choices=toml_array_in(ot,"choice");
        for(int j=0;j<array_size(choices);++j){
            auto c=toml_table_at(choices,j);Choice choice{text(c,"value"),text(c,"label")};
            if(!c||choice.value.empty()||choice.label.empty()||std::any_of(o.choices.begin(),o.choices.end(),[&](const Choice &v){return v.value==choice.value;}))return false;
            o.choices.push_back(std::move(choice));
        }
        if(!valid_value(o,o.value))return false;
        o.initial=o.value;f->options.push_back(std::move(o));
    }
    auto migrations=toml_array_in(t,"legacy_settings");
    for(int i=0;i<array_size(migrations);++i){
        auto mt=toml_table_at(migrations,i);Migration m;
        if(!mt)return false;
        m.feature=text(mt,"feature");m.file=text(mt,"file");m.enabled_key=text(mt,"enabled_key","enabled");m.section=text(mt,"section");
        auto f=feature(&p,m.feature.c_str());
        if(!f||m.file.empty()||m.file=="."||m.file==".."||m.file.find_first_of("/\\:\r\n")!=std::string::npos)return false;
        auto keys=toml_table_in(mt,"option_keys");
        for(int k=0;keys&&toml_key_in(keys,k);++k){const char *key=toml_key_in(keys,k);std::string old=text(keys,key);if(!option(f,key)||old.empty())return false;m.options[key]=old;}
        p.migrations.push_back(std::move(m));
    }
    if(auto old=package(p.id.c_str())){if(newer(p.version,old->version))*old=std::move(p);}
    else packages.push_back(std::move(p));
    return true;
}

const std::string &reason(const Package &p,const Feature &f)
{
    static const std::string mismatch="This mod does not match the selected cartridge.";
    static const std::string no_plugin="This build does not include the plugin this mod needs.";
    if(f.plugin_missing)return no_plugin;
    if(!f.config_error.empty())return f.config_error;
    if(!f.status.empty())return f.status;
    if(!image_hash.empty()&&!compatible(p))return mismatch;
    static const std::string none;return none;
}
// An unusable saved choice turns the feature off, so it shows while off too.
const std::string &shown(const Package &p,const Feature &f)
{static const std::string none;return f.enabled||!f.config_error.empty()?reason(p,f):none;}
} // namespace

extern "C" void genesis_preloaded_mod_initialize(const char *settings,const char *game)
{
    bool migrated=false;
    {
      std::lock_guard<std::mutex> lock(mutex);if(initialized)return;initialized=true;
      settings_path=settings?settings:"";
      Ini raw;bool have_raw=false;
      try{
        // Read the shared file first: a later catalog failure still keeps it.
        Ini saved;have_raw=read_ini(std::filesystem::u8path(settings_path),saved,&raw);
        for(auto path:genesis_preloaded_manifests)if(path&&!manifest(path,game?game:""))
            catalog_error="A bundled mod's settings could not be read.";
        for(auto &p:packages){
            for(auto &f:p.features){auto it=saved.find(section(p,f));if(it!=saved.end())load_feature(f,it->second,"enabled");}
            for(auto &m:p.migrations){
                auto f=feature(&p,m.feature.c_str());if(f->saved)continue;
                Ini legacy;if(!read_ini(std::filesystem::u8path(settings_path).parent_path()/std::filesystem::u8path(m.file),legacy))continue;
                auto it=legacy.find(m.section);if(it!=legacy.end()&&it->second.count(m.enabled_key)){
                    load_feature(*f,it->second,m.enabled_key,&m.options);migrated=true;
                }
            }
        }
      }catch(...){packages.clear();catalog_error="Bundled mod settings are unavailable. The original game is selected.";}
      // After any clear() above, so an unusable catalog keeps every choice.
      try{if(have_raw)keep_unclaimed(raw);}catch(...){kept.clear();}
      // Standalone starts have no Mods page: say once why an enabled mod is off.
      for(const auto &p:packages)for(const auto &f:p.features)if(f.enabled&&f.plugin_missing)
          fprintf(stderr,"[mods] %s/%s: %s\n",p.id.c_str(),f.id.c_str(),reason(p,f).c_str());
    }
    // Initial common settings and controller bindings are already loaded.
    // Save outside the catalog lock: the common serializer appends our state.
    if(migrated&&!app_config_save(settings_path.c_str())){
        std::lock_guard<std::mutex> lock(mutex);
        catalog_error="Your previous mod choice could not be saved. It will be tried again next time.";
    }
}
extern "C" void genesis_preloaded_mod_bind_image(const char *digest)
{std::lock_guard<std::mutex> lock(mutex);image_hash=digest?digest:"";}
extern "C" void genesis_preloaded_mod_write_settings(FILE *file)
{
    std::lock_guard<std::mutex> lock(mutex);if(!file)return;
    // Only the player's choices: an untouched feature keeps following its manifest default.
    for(const auto &p:packages)for(const auto &f:p.features){
        if(!f.saved)continue;
        fprintf(file,"[%s]\nenabled = %d\n",section(p,f).c_str(),f.enabled?1:0);
        for(const auto &o:f.options)fprintf(file,"%s = %s\n",o.id.c_str(),quote(o.value).c_str());
        fputc('\n',file);
    }
    for(const auto &s:kept){
        fprintf(file,"[%s]\n",s.first.c_str());
        for(const auto &v:s.second)fprintf(file,"%s = %s\n",v.first.c_str(),v.second.c_str());
        fputc('\n',file);
    }
}
extern "C" int genesis_preloaded_mod_feature_enabled(const char *p,const char *f)
{
    std::lock_guard<std::mutex> lock(mutex);auto pkg=package(p);auto ft=feature(pkg,f);
    return ft&&ft->enabled&&!ft->plugin_missing&&ft->config_error.empty()&&compatible(*pkg);
}
extern "C" int genesis_preloaded_mod_option(const char *p,const char *f,const char *o,char *out,size_t capacity)
{
    if(out&&capacity)*out=0;
    std::lock_guard<std::mutex> lock(mutex);auto pkg=package(p);auto ft=feature(pkg,f);
    auto opt=option(ft,o);
    if(!ft||!ft->enabled||ft->plugin_missing||!ft->config_error.empty()||!compatible(*pkg)||
       !opt||!out||opt->value.size()>=capacity)return 0;
    memcpy(out,opt->value.c_str(),opt->value.size()+1);return 1;
}
extern "C" int genesis_preloaded_mod_register_plugin(const char *name)
{
    std::lock_guard<std::mutex> lock(mutex);
    if(!name||!id(name)||initialized)return 0;
    if(std::find(provided_plugins.begin(),provided_plugins.end(),name)==provided_plugins.end())
        provided_plugins.push_back(name);
    return 1;
}
extern "C" int genesis_preloaded_mod_plugin_package(const char *plugin,char *package_out,size_t package_capacity,
    char *feature_out,size_t feature_capacity,char *root_out,size_t root_capacity)
{
    if(package_out&&package_capacity)*package_out=0;
    if(feature_out&&feature_capacity)*feature_out=0;
    if(root_out&&root_capacity)*root_out=0;
    if(!plugin||!package_out||!feature_out||!root_out)return 0;
    std::lock_guard<std::mutex> lock(mutex);
    for(const auto &p:packages)for(const auto &f:p.features){
        if(!f.enabled||f.plugin_missing||!f.config_error.empty()||!compatible(p)||
           std::find(f.plugins.begin(),f.plugins.end(),plugin)==f.plugins.end())continue;
        if(p.id.size()>=package_capacity||f.id.size()>=feature_capacity||p.root.size()>=root_capacity)return 0;
        memcpy(package_out,p.id.c_str(),p.id.size()+1);
        memcpy(feature_out,f.id.c_str(),f.id.size()+1);
        memcpy(root_out,p.root.c_str(),p.root.size()+1);
        return 1;
    }
    return 0;
}
extern "C" void genesis_preloaded_mod_report_error(const char *p,const char *f,const char *error)
{
    std::lock_guard<std::mutex> lock(mutex);auto ft=feature(package(p),f);
    if(ft)ft->status=error?error:"";
    if(error&&*error)fprintf(stderr,"[mods] %s/%s: %s\n",p?p:"",f?f:"",error);
}

#if RECOMP_LAUNCHER
namespace {
const RecompLauncherCModProvider *base;
template<size_t N> void copy(char (&out)[N],const std::string &value){snprintf(out,N,"%s",value.c_str());}
size_t feature_count(){size_t n=0;for(const auto &p:packages)n+=p.features.size();return n;}
Feature *indexed_feature(int index,Package **owner)
{if(index<0)return nullptr;for(auto &p:packages){if(size_t(index)<p.features.size()){*owner=&p;return &p.features[size_t(index)];}index-=int(p.features.size());}return nullptr;}
#define BASE(member, ...) (base&&base->member?base->member(base->ctx,__VA_ARGS__):0)
int package_count(void *){return int(packages.size())+(base&&base->package_count?base->package_count(base->ctx):0);}
int features(void *){return int(feature_count())+(base&&base->feature_count?base->feature_count(base->ctx):0);}
int package_get(void *,int index,RecompLauncherCModPackage *out)
{
    if(index>=int(packages.size()))return BASE(package_get,index-int(packages.size()),out);
    if(index<0||!out)return 0;std::lock_guard<std::mutex> lock(mutex);const auto &p=packages[size_t(index)];memset(out,0,sizeof *out);
    copy(out->id,p.id);copy(out->version,p.version);copy(out->name,p.name);copy(out->author,p.author);copy(out->description,p.description);copy(out->license,p.license);copy(out->source_name,p.source_name);copy(out->source_url,p.source_url);
    for(const auto &f:p.features){out->enabled|=f.enabled;if(!shown(p,f).empty()){out->has_error=1;copy(out->status,shown(p,f));}}
    return 1;
}
int feature_get(void *,int index,RecompLauncherCModFeature *out)
{
    int ours=int(feature_count());if(index>=ours)return BASE(feature_get,index-ours,out);
    if(index<0||!out)return 0;std::lock_guard<std::mutex> lock(mutex);Package *p;auto f=indexed_feature(index,&p);if(!f)return 0;memset(out,0,sizeof *out);
    copy(out->id,f->id);copy(out->package_id,p->id);copy(out->package_name,p->name);copy(out->package_version,p->version);copy(out->name,f->name);copy(out->author,p->author);copy(out->description,f->description);copy(out->group,f->group);copy(out->source_name,p->source_name);copy(out->source_url,p->source_url);
    out->enabled=f->enabled;out->option_count=int(f->options.size());out->hidden=f->hidden;out->channel=f->channel;
    const auto &why=shown(*p,*f);out->has_error=!why.empty();copy(out->status,out->has_error?why:f->enabled?"Enabled at next game start":"Off");return 1;
}
int option_get(void *,const char *p,const char *f,int index,RecompLauncherCModOption *out)
{
    if(!package(p))return BASE(feature_option_get,p,f,index,out);
    std::lock_guard<std::mutex> lock(mutex);auto ft=feature(package(p),f);if(!ft||!out||index<0||size_t(index)>=ft->options.size())return 0;
    const auto &o=ft->options[size_t(index)];memset(out,0,sizeof *out);copy(out->id,o.id);copy(out->label,o.label);copy(out->description,o.description);copy(out->group,o.group);copy(out->value,o.value);copy(out->default_value,o.initial);
    out->type=o.type=="choice"?RECOMP_MOD_OPTION_CHOICE:o.type=="integer"?RECOMP_MOD_OPTION_INTEGER:RECOMP_MOD_OPTION_BOOLEAN;out->choice_count=int(o.choices.size());out->min_value=o.minimum;out->max_value=o.maximum;out->step=o.step;return 1;
}
int choice_get(void *,const char *p,const char *f,const char *o,int index,RecompLauncherCModChoice *out)
{
    if(!package(p))return BASE(feature_choice_get,p,f,o,index,out);
    std::lock_guard<std::mutex> lock(mutex);auto opt=option(feature(package(p),f),o);if(!opt||!out||index<0||size_t(index)>=opt->choices.size())return 0;
    memset(out,0,sizeof *out);copy(out->value,opt->choices[size_t(index)].value);copy(out->label,opt->choices[size_t(index)].label);return 1;
}
int enable(void *,const char *p,const char *f,int on)
{
    if(!package(p))return BASE(feature_enable,p,f,on);
    std::lock_guard<std::mutex> lock(mutex);auto ft=feature(package(p),f);if(!ft)return 0;ft->enabled=on!=0;ft->saved=true;ft->config_error.clear();edit_error.clear();return 1;
}
int set_option(void *,const char *p,const char *f,const char *o,const char *value)
{
    if(!package(p))return BASE(feature_set_option,p,f,o,value);
    std::lock_guard<std::mutex> lock(mutex);auto ft=feature(package(p),f);auto opt=option(ft,o);
    if(!opt||!value||!valid_value(*opt,value)){edit_error="Choose a value offered by this mod.";return 0;}
    opt->value=value;ft->saved=true;ft->config_error.clear();edit_error.clear();return 1;
}
int set_enabled(void *,const char *p,int on)
{
    if(!package(p))return BASE(set_enabled,p,on);
    std::lock_guard<std::mutex> lock(mutex);for(auto &f:package(p)->features){f.enabled=on!=0;f.saved=true;f.config_error.clear();}edit_error.clear();return 1;
}
int commit(void *,const char *image)
{
    // This stays on the ordinary UI thread. Common save appends these selections
    // to settings.ini together with controller and existing built-in mod choices.
    return base&&base->commit?base->commit(base->ctx,image):app_config_save(settings_path.c_str());
}
const char *last_error(void *)
{return !edit_error.empty()?edit_error.c_str():base&&base->last_error?base->last_error(base->ctx):"";}
int diagnostics(void *,const char *p,const char *f)
{
    if(!package(p))return BASE(diagnostic_count,p,f);
    std::lock_guard<std::mutex> lock(mutex);auto pkg=package(p);auto ft=feature(pkg,f);return ft&&!shown(*pkg,*ft).empty();
}
int diagnostic_get(void *,const char *p,const char *f,int index,RecompLauncherCModDiagnostic *out)
{
    if(!package(p))return BASE(diagnostic_get,p,f,index,out);
    std::lock_guard<std::mutex> lock(mutex);auto pkg=package(p);auto ft=feature(pkg,f);if(index||!out||!ft||shown(*pkg,*ft).empty())return 0;
    memset(out,0,sizeof *out);out->severity=RECOMP_MOD_DIAGNOSTIC_ERROR;copy(out->resource,ft->name);copy(out->message,shown(*pkg,*ft));copy(out->related_package_id,pkg->id);copy(out->related_feature_id,ft->id);return 1;
}
int catalog_count(void *){return (!catalog_error.empty()?1:0)+(base&&base->catalog_diagnostic_count?base->catalog_diagnostic_count(base->ctx):0);}
int catalog_get(void *,int index,RecompLauncherCModDiagnostic *out)
{
    if(catalog_error.empty())return BASE(catalog_diagnostic_get,index,out);
    if(index>0)return BASE(catalog_diagnostic_get,index-1,out);
    if(index<0||!out)return 0;memset(out,0,sizeof *out);out->severity=RECOMP_MOD_DIAGNOSTIC_ERROR;copy(out->resource,"Bundled mods");copy(out->message,catalog_error);return 1;
}
#undef BASE
}
extern "C" const RecompLauncherCModProvider *genesis_preloaded_mod_provider(const RecompLauncherCModProvider *common)
{
    if(packages.empty()&&catalog_error.empty())return common;
    static RecompLauncherCModProvider provider;if(common==&provider)return common;base=common;
    if(common)provider=*common;else memset(&provider,0,sizeof provider);
    // Preserve common ctx for optional callbacks copied from the base provider.
    provider.package_count=package_count;provider.package_get=package_get;provider.set_enabled=set_enabled;
    provider.feature_count=features;provider.feature_get=feature_get;provider.feature_option_get=option_get;provider.feature_choice_get=choice_get;provider.feature_enable=enable;provider.feature_set_option=set_option;
    provider.commit=commit;provider.last_error=last_error;provider.diagnostic_count=diagnostics;provider.diagnostic_get=diagnostic_get;
    provider.catalog_diagnostic_count=catalog_count;provider.catalog_diagnostic_get=catalog_get;
    provider.commit_worker_safe=0;provider.commit_with_progress=nullptr;provider.try_commit=nullptr;provider.preparation_revision=nullptr;
#ifdef RECOMP_LAUNCHER_HAS_PREPARE_ONLY_MODS
    provider.prepare_with_progress=nullptr;
#endif
    return &provider;
}
#else
extern "C" const RecompLauncherCModProvider *genesis_preloaded_mod_provider(const RecompLauncherCModProvider *common){return common;}
#endif
#endif
