#include "remote_thumbnail_preference.hpp"
#include <QSocketNotifier>
#include <cstdio>
#include <unistd.h>
int main(int argc,char**argv){
 QCoreApplication app(argc,argv);QObject a,b;auto&prefs=RemoteThumbnailPreference::instance();
 auto receipt=[](const char*label,bool yes){printf("%s %d\n",label,yes);fflush(stdout);};
 prefs.observe(&a,[&](bool yes){receipt("a",yes);});prefs.observe(&b,[&](bool yes){receipt("b",yes);});
 QSocketNotifier in(STDIN_FILENO,QSocketNotifier::Read,&app);QObject::connect(&in,&QSocketNotifier::activated,&app,[&]{char c;if(read(STDIN_FILENO,&c,1)!=1||c=='q'){app.quit();return;}if(c=='0'||c=='1')prefs.setEnabled(c=='1');if(c=='?')receipt("state",prefs.isEnabled());});
 return app.exec();
}
