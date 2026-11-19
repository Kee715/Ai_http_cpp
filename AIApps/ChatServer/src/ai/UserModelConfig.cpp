#include "ai/UserModelConfig.h"
#include <nlohmann/json.hpp>
using json = nlohmann::json;
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <curl/curl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
// 可以为部署单独指定配置目录；不在环境变量中存放用户的 API Key。
const std::string directory = [] {
    const char* path = std::getenv("AI_MODEL_CONFIG_DIR");
    return path && *path ? std::string(path) : std::string(".model-config");
}();
using CipherContext = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;

void ensureDirectory() {
    if (mkdir(directory.c_str(), 0700) != 0 && errno != EEXIST) throw std::runtime_error("无法创建模型配置目录");
    struct stat st{};
    if (lstat(directory.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || (st.st_mode & 077) != 0) throw std::runtime_error("模型配置目录权限不安全");
}
void writeAll(int fd, const unsigned char* data, size_t size) {
    while (size) { ssize_t n = write(fd, data, size); if (n < 0 && errno == EINTR) continue; if (n <= 0) throw std::runtime_error("无法写入模型配置"); data += n; size -= n; }
}
std::array<unsigned char, 32> masterKey() {
    ensureDirectory();
    const std::string path=directory+"/master.key";
    int fd=open(path.c_str(), O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW, 0600);
    if (fd < 0) throw std::runtime_error("无法打开模型配置密钥");
    try {
        if (flock(fd, LOCK_EX) != 0) throw std::runtime_error("无法锁定模型配置密钥");
        struct stat st{}; if (fstat(fd,&st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & 077)) throw std::runtime_error("模型配置密钥权限不安全");
        std::array<unsigned char,32> key{};
        if (st.st_size == 0) { if (RAND_bytes(key.data(),key.size()) != 1) throw std::runtime_error("无法生成模型配置密钥"); writeAll(fd,key.data(),key.size()); if (fsync(fd) != 0) throw std::runtime_error("无法保存模型配置密钥"); }
        else { if(st.st_size != static_cast<off_t>(key.size()) || pread(fd,key.data(),key.size(),0) != static_cast<ssize_t>(key.size())) throw std::runtime_error("模型配置密钥无效"); }
        flock(fd,LOCK_UN); close(fd); return key;
    } catch (...) { close(fd); throw; }
}
std::string hex(const unsigned char* data,size_t length) {
    static const char* d="0123456789abcdef"; std::string out; out.reserve(length*2);
    for(size_t i=0;i<length;++i){out.push_back(d[data[i]>>4]);out.push_back(d[data[i]&15]);} return out;
}
std::vector<unsigned char> unhex(const std::string& s) {
    if(s.size()%2 || s.size()>8192) throw std::runtime_error("模型配置损坏");
    auto digit=[](char c)->int { if(c>='0'&&c<='9')return c-'0'; if(c>='a'&&c<='f')return c-'a'+10; return -1; };
    std::vector<unsigned char> out; out.reserve(s.size()/2);
    for(size_t i=0;i<s.size();i+=2){int a=digit(s[i]),b=digit(s[i+1]);if(a<0||b<0)throw std::runtime_error("模型配置损坏");out.push_back((a<<4)|b);}return out;
}
std::string aad(const std::string& userId,const std::string& url) { return userId+"\n"+url; }
json encryptKey(const std::string& userId,const UserModelConfig& config) {
    auto key=masterKey();std::array<unsigned char,12> iv{};std::array<unsigned char,16> tag{};
    if(RAND_bytes(iv.data(),iv.size())!=1)throw std::runtime_error("无法生成随机数");
    CipherContext ctx(EVP_CIPHER_CTX_new(),EVP_CIPHER_CTX_free);if(!ctx)throw std::runtime_error("无法初始化加密");
    std::vector<unsigned char> out(config.apiKey.size()+16);int n=0,total=0;std::string associated=aad(userId,config.baseUrl);
    if(EVP_EncryptInit_ex(ctx.get(),EVP_aes_256_gcm(),nullptr,nullptr,nullptr)!=1 || EVP_CIPHER_CTX_ctrl(ctx.get(),EVP_CTRL_GCM_SET_IVLEN,iv.size(),nullptr)!=1 || EVP_EncryptInit_ex(ctx.get(),nullptr,nullptr,key.data(),iv.data())!=1 || EVP_EncryptUpdate(ctx.get(),nullptr,&n,reinterpret_cast<const unsigned char*>(associated.data()),associated.size())!=1 || EVP_EncryptUpdate(ctx.get(),out.data(),&n,reinterpret_cast<const unsigned char*>(config.apiKey.data()),config.apiKey.size())!=1)throw std::runtime_error("模型密钥加密失败");
    total=n;if(EVP_EncryptFinal_ex(ctx.get(),out.data()+total,&n)!=1 || EVP_CIPHER_CTX_ctrl(ctx.get(),EVP_CTRL_GCM_GET_TAG,tag.size(),tag.data())!=1)throw std::runtime_error("模型密钥加密失败");total+=n;
    return {{"baseUrl",config.baseUrl},{"model",config.model},{"iv",hex(iv.data(),iv.size())},{"tag",hex(tag.data(),tag.size())},{"ciphertext",hex(out.data(),total)}};
}
std::string decryptKey(const std::string& userId,const json& j) {
    auto key=masterKey();auto iv=unhex(j.at("iv").get<std::string>()),tag=unhex(j.at("tag").get<std::string>()),data=unhex(j.at("ciphertext").get<std::string>());
    if(iv.size()!=12||tag.size()!=16)throw std::runtime_error("模型配置损坏");
    CipherContext ctx(EVP_CIPHER_CTX_new(),EVP_CIPHER_CTX_free);std::vector<unsigned char> out(data.size()+16);int n=0,total=0;std::string associated=aad(userId,j.at("baseUrl").get<std::string>());
    if(!ctx || EVP_DecryptInit_ex(ctx.get(),EVP_aes_256_gcm(),nullptr,nullptr,nullptr)!=1 || EVP_CIPHER_CTX_ctrl(ctx.get(),EVP_CTRL_GCM_SET_IVLEN,iv.size(),nullptr)!=1 || EVP_DecryptInit_ex(ctx.get(),nullptr,nullptr,key.data(),iv.data())!=1 || EVP_DecryptUpdate(ctx.get(),nullptr,&n,reinterpret_cast<const unsigned char*>(associated.data()),associated.size())!=1 || EVP_DecryptUpdate(ctx.get(),out.data(),&n,data.data(),data.size())!=1)throw std::runtime_error("模型密钥解密失败");
    total=n;if(EVP_CIPHER_CTX_ctrl(ctx.get(),EVP_CTRL_GCM_SET_TAG,tag.size(),tag.data())!=1 || EVP_DecryptFinal_ex(ctx.get(),out.data()+total,&n)!=1)throw std::runtime_error("模型密钥解密失败");total+=n;return std::string(reinterpret_cast<char*>(out.data()),total);
}
std::string filePath(const std::string& userId) { if (userId.size() < 3 || userId.size() > 32 ||
    !std::all_of(userId.begin(), userId.end(), [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '_';
    })) throw std::runtime_error("用户无效");
    return directory+"/user-"+userId+".json"; }
bool publicIPv4(uint32_t n) {
    unsigned a=n>>24,b=(n>>16)&255,c=(n>>8)&255;
    return a!=0 && a!=10 && a!=127 && a<224 && !(a==100&&b>=64&&b<=127) && !(a==169&&b==254) && !(a==172&&b>=16&&b<=31) && !(a==192&&b==168) && !(a==192&&b==0&&c==0) && !(a==198&&(b==18||b==19)) && !(a==192&&b==0&&c==2) && !(a==198&&b==51&&c==100) && !(a==203&&b==0&&c==113);
}
}

bool UserModelConfigStore::load(const std::string& userId,UserModelConfig& config) {
    ensureDirectory();const auto path=filePath(userId);std::ifstream in(path);if(!in){if(access(path.c_str(),F_OK)!=0&&errno==ENOENT)return false;throw std::runtime_error("无法读取模型配置");}
    json j;in>>j;config.baseUrl=j.at("baseUrl").get<std::string>();config.model=j.at("model").get<std::string>();config.apiKey=decryptKey(userId,j);return true;
}
void UserModelConfigStore::save(const std::string& userId,const UserModelConfig& config) {
    validateEndpoint(config.baseUrl,false);
    if(config.model.empty()||config.model.size()>200||config.model.find_first_of("\r\n")!=std::string::npos)throw std::runtime_error("请输入有效的模型名称");
    if(config.apiKey.empty()||config.apiKey.size()>2048||(config.apiKey.find_first_of("\r\n")!=std::string::npos || config.apiKey.find('\0')!=std::string::npos))throw std::runtime_error("请输入有效的 API Key");
    auto data=encryptKey(userId,config).dump();const auto path=filePath(userId);std::array<unsigned char,12> random{};if(RAND_bytes(random.data(),random.size())!=1)throw std::runtime_error("无法生成随机数");
    std::string temp=path+"."+hex(random.data(),random.size())+".tmp";int fd=open(temp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);if(fd<0)throw std::runtime_error("无法保存模型配置");
    try{writeAll(fd,reinterpret_cast<const unsigned char*>(data.data()),data.size());if(fsync(fd)!=0)throw std::runtime_error("无法保存模型配置");close(fd);fd=-1;if(rename(temp.c_str(),path.c_str())!=0)throw std::runtime_error("无法保存模型配置");}catch(...){if(fd>=0)close(fd);unlink(temp.c_str());throw;}
}
void UserModelConfigStore::remove(const std::string& userId){ensureDirectory();if(unlink(filePath(userId).c_str())!=0&&errno!=ENOENT)throw std::runtime_error("无法删除模型配置");}
ValidatedModelEndpoint UserModelConfigStore::validateEndpoint(const std::string& base,bool resolve) {
    if(base.empty()||base.size()>1000)throw std::runtime_error("请输入有效的 HTTPS API 地址");
    std::unique_ptr<CURLU,decltype(&curl_url_cleanup)> url(curl_url(),curl_url_cleanup);if(!url||curl_url_set(url.get(),CURLUPART_URL,base.c_str(),0)!=CURLUE_OK)throw std::runtime_error("API 地址无效");
    auto get=[&](CURLUPart part)->std::string{char* raw=nullptr;if(curl_url_get(url.get(),part,&raw,0)!=CURLUE_OK)return {};std::string value(raw);curl_free(raw);return value;};
    const std::string scheme=get(CURLUPART_SCHEME),host=get(CURLUPART_HOST),port=get(CURLUPART_PORT),query=get(CURLUPART_QUERY),fragment=get(CURLUPART_FRAGMENT),user=get(CURLUPART_USER),password=get(CURLUPART_PASSWORD);
    if(scheme!="https"||host.empty()||host.find(':')!=std::string::npos||!query.empty()||!fragment.empty()||!user.empty()||!password.empty())throw std::runtime_error("API 地址必须是公网 HTTPS 地址，且不能包含账号、查询参数或锚点");
    if(host=="localhost"||host.find('.')==std::string::npos)throw std::runtime_error("不允许使用内网 API 地址");
    in_addr literal{};
    if (inet_pton(AF_INET, host.c_str(), &literal) == 1 && !publicIPv4(ntohl(literal.s_addr))) throw std::runtime_error("不允许使用内网或保留地址");
    std::string path=get(CURLUPART_PATH);while(path.size()>1&&path.back()=='/')path.pop_back();if(path=="/")path.clear();if(path.size()<17||path.compare(path.size()-17,17,"/chat/completions")!=0)path+="/chat/completions";
    if(curl_url_set(url.get(),CURLUPART_PATH,path.c_str(),0)!=CURLUE_OK)throw std::runtime_error("API 地址无效");
    ValidatedModelEndpoint out;out.url=get(CURLUPART_URL);if(!resolve)return out;
    struct addrinfo hints{};hints.ai_family=AF_INET;hints.ai_socktype=SOCK_STREAM;struct addrinfo* raw=nullptr;
    if(getaddrinfo(host.c_str(),nullptr,&hints,&raw)!=0)throw std::runtime_error("无法解析模型服务地址");
    std::unique_ptr<struct addrinfo,decltype(&freeaddrinfo)> addresses(raw,freeaddrinfo);std::string selected;
    for(auto p=addresses.get();p;p=p->ai_next){auto* v=reinterpret_cast<sockaddr_in*>(p->ai_addr);if(!publicIPv4(ntohl(v->sin_addr.s_addr)))throw std::runtime_error("不允许访问内网或保留地址");char text[INET_ADDRSTRLEN];if(inet_ntop(AF_INET,&v->sin_addr,text,sizeof(text))&&!selected.size())selected=text;}
    if(selected.empty())throw std::runtime_error("无法解析公网 IPv4 地址");out.pinnedAddress=host+":"+(port.empty()?"443":port)+":"+selected;return out;
}
