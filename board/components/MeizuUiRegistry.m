/* Development-root service registration and extension-discovery probe. Uses the installed Apple bundles;
 * no replacement widget images, signing identities or generated application data.
 * QEMU-only diagnostic: MEIZU21_UI_REGISTRY_PROBE=1 builds it into the bootstrap volume.
 */
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <dirent.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

@interface NSObject (MeizuApplicationRegistry)
+ (id)defaultWorkspace;
+ (id)applicationProxyForIdentifier:(NSString *)identifier;
+ (id)extensionsWithMatchingAttributes:(NSDictionary *)attributes error:(NSError **)error;
- (BOOL)registerApplication:(NSURL *)url;
- (BOOL)registerApplicationDictionary:(NSDictionary *)dictionary;
- (BOOL)registerPlugin:(NSURL *)url;
- (NSArray *)plugInKitPlugins;
- (NSArray *)installedPlugins;
@end

static time_t started;
#define STAMP ((long)(time(NULL)-started))

/* Directory entry counts: the containers and caches a widget or poster extension needs. */
static void probe_directories(void) {
 const char *paths[]={
  "/private/var/containers/Data/PluginKitPlugin","/private/var/containers/Bundle/Application",
  "/private/var/containers/Data/System","/private/var/mobile/Containers/Data/PluginKitPlugin",
  "/private/var/mobile/Containers/Data/Application","/private/var/db/lsd","/private/var/mobile/Library/Caches/com.apple.chronod",
  "/private/var/mobile/Library/ChronoServices","/private/var/mobile/Library/Caches/com.apple.chrono",
  "/private/var/mobile/Library/Application Support/PRBPosterExtensionDataStore","/private/var/mobile/Library/Wallpaper",
  "/private/var/mobile/Library/SpringBoard"};
 for(unsigned i=0;i<sizeof(paths)/sizeof(paths[0]);i++){
  DIR *d=opendir(paths[i]);
  if(!d){fprintf(stderr,"MEIZU PROBE[%ld]: dir %s errno=%d\n",STAMP,paths[i],errno);continue;}
  unsigned n=0;while(readdir(d))n++;closedir(d);
  fprintf(stderr,"MEIZU PROBE[%ld]: dir %s entries=%u\n",STAMP,paths[i],n>2?n-2:0);
 }
}

/* NSExtension discovery for the extension points the home screen and lock screen depend on. */
static void probe_extensions(void) {
 Class ext=NSClassFromString(@"NSExtension");
 NSArray *points=@[@"com.apple.widgetkit-extension",@"com.apple.posterkit.provider",@"com.apple.intents-service",@"com.apple.widget-extension"];
 if(!ext || ![ext respondsToSelector:@selector(extensionsWithMatchingAttributes:error:)]){
  fprintf(stderr,"MEIZU PROBE[%ld]: NSExtension discovery selector unavailable\n",STAMP);return;
 }
 for(NSString *point in points){
  @try{
   NSError *error=nil;
   NSArray *found=[ext extensionsWithMatchingAttributes:@{@"NSExtensionPointIdentifier":point} error:&error];
   fprintf(stderr,"MEIZU PROBE[%ld]: NSExtension point=%s count=%lu error=%s\n",STAMP,point.UTF8String,(unsigned long)found.count,error?error.description.UTF8String:"none");
   unsigned shown=0;
   for(id item in found){if(shown++>=12)break;fprintf(stderr,"MEIZU PROBE[%ld]:   %s\n",STAMP,[[item valueForKey:@"identifier"] description].UTF8String);}
  }@catch(NSException *e){fprintf(stderr,"MEIZU PROBE[%ld]: NSExtension point=%s exception=%s\n",STAMP,point.UTF8String,e.reason.UTF8String);}
 }
}

/* LaunchServices view of the plug-ins registered by the dictionary registration below. */
static void probe_launchservices(void) {
 Class workspaceClass=NSClassFromString(@"LSApplicationWorkspace");
 if(!workspaceClass)return;
 id workspace=[workspaceClass defaultWorkspace];
 @try{
  NSArray *plugins=[workspace installedPlugins];
  unsigned widget=0,poster=0;
  for(id p in plugins){
   NSString *protocol=[[p valueForKey:@"protocol"] description];
   if([protocol containsString:@"widgetkit"])widget++;
   if([protocol containsString:@"posterkit"])poster++;
  }
  fprintf(stderr,"MEIZU PROBE[%ld]: LaunchServices installedPlugins=%lu widgetkit=%u posterkit=%u\n",STAMP,(unsigned long)plugins.count,widget,poster);
  unsigned shown=0;
  for(id plugin in plugins){
   if(shown++>=8)break;
   fprintf(stderr,"MEIZU PROBE[%ld]:   plugin %s protocol=%s\n",STAMP,[[plugin valueForKey:@"pluginIdentifier"] description].UTF8String,[[plugin valueForKey:@"protocol"] description].UTF8String);
  }
 }@catch(NSException *e){fprintf(stderr,"MEIZU PROBE[%ld]: LaunchServices exception=%s\n",STAMP,e.reason.UTF8String);}
}

/* Each round runs on its own queue so that a blocked synchronous XPC call is reported, not silent. */
static void probe_round(const char *label) {
 fprintf(stderr,"MEIZU PROBE[%ld]: round %s begin\n",STAMP,label);
 probe_directories();
 dispatch_group_t group=dispatch_group_create();
 dispatch_group_async(group,dispatch_get_global_queue(QOS_CLASS_DEFAULT,0),^{probe_extensions();});
 dispatch_group_async(group,dispatch_get_global_queue(QOS_CLASS_DEFAULT,0),^{probe_launchservices();});
 long late=dispatch_group_wait(group,dispatch_time(DISPATCH_TIME_NOW,(int64_t)150*NSEC_PER_SEC));
 fprintf(stderr,"MEIZU PROBE[%ld]: round %s %s\n",STAMP,label,late?"TIMED OUT (a discovery call is still blocked)":"end");
}

int main(void) {
 started=time(NULL);
 @autoreleasepool {
  dlopen("/System/Library/Frameworks/MobileCoreServices.framework/MobileCoreServices",RTLD_NOW);
  Class workspaceClass=NSClassFromString(@"LSApplicationWorkspace");
  if(!workspaceClass){fprintf(stderr,"MEIZU REGISTRY: LaunchServices class unavailable\n");return 1;}
  /* Probe before registering (what the system knows by itself), then again after. */
  sleep(45);
  probe_round("before-registration");
  id workspace=[workspaceClass defaultWorkspace];
  for(NSString *path in @[@"/Applications/MobileCal.app",@"/Applications/Weather.app"]){
   NSDictionary *info=[NSDictionary dictionaryWithContentsOfFile:[path stringByAppendingPathComponent:@"Info.plist"]];
   NSString *identifier=info[@"CFBundleIdentifier"];
   if(!identifier)continue;
   fprintf(stderr,"MEIZU REGISTRY: registering %s\n",identifier.UTF8String);
   NSMutableDictionary *application=[info mutableCopy];
   application[@"Path"]=path;
   application[@"ApplicationType"]=@"System";
   application[@"IsContainerized"]=@NO;
   application[@"Container"]=@"/var/mobile";
   NSDictionary *environment=@{@"HOME":@"/var/mobile",@"CFFIXED_USER_HOME":@"/var/mobile",@"TMPDIR":@"/var/tmp"};
   application[@"EnvironmentVariables"]=environment;
   NSMutableDictionary *extensions=[NSMutableDictionary dictionary];
   NSString *plugins=[path stringByAppendingPathComponent:@"PlugIns"];
   for(NSString *name in [[NSFileManager defaultManager] contentsOfDirectoryAtPath:plugins error:nil]){
    if(![name.pathExtension isEqualToString:@"appex"])continue;
    NSString *pluginPath=[plugins stringByAppendingPathComponent:name];
    NSMutableDictionary *plugin=[[NSDictionary dictionaryWithContentsOfFile:[pluginPath stringByAppendingPathComponent:@"Info.plist"]] mutableCopy];
    if(!plugin[@"CFBundleIdentifier"])continue;
    plugin[@"Path"]=pluginPath;
    plugin[@"ApplicationType"]=@"PluginKitPlugin";
    plugin[@"PluginOwnerBundleID"]=identifier;
    plugin[@"IsContainerized"]=@NO;
    plugin[@"Container"]=@"/var/mobile";
    plugin[@"EnvironmentVariables"]=environment;
    extensions[plugin[@"CFBundleIdentifier"]]=plugin;
   }
   application[@"_LSBundlePlugins"]=extensions;
   BOOL registered=[workspace registerApplicationDictionary:application];
   fprintf(stderr,"MEIZU REGISTRY: %s registered=%d extensions=%lu\n",identifier.UTF8String,registered,(unsigned long)extensions.count);
  }
  probe_round("after-registration");
  sleep(120);
  probe_round("after-120s");
 }
 return 0;
}
