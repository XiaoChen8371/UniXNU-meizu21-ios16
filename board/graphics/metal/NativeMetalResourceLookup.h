// SPDX-License-Identifier: MIT
// Resources omitted by the small system-root selector, restored byte-for-byte
// from this phone's iOS 16.5 IPSW on the read-only boot extension volume.
#pragma once
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <unistd.h>

static NSString *meizuMetalResourceFile(NSString *original){
 if(![original hasPrefix:@"/System/Library/"] ||
    ![original.pathExtension isEqualToString:@"metallib"])return nil;
 NSString *path=[@"/System/Library/Extensions/MeizuShaderResources" stringByAppendingPathComponent:[original substringFromIndex:1]];
 return access(path.fileSystemRepresentation,R_OK)==0?path:nil;
}
static NSURL *(*meizuMetalOriginalResource)(NSBundle *,SEL,NSString *,NSString *);
static NSURL *(*meizuMetalOriginalResourceIn)(NSBundle *,SEL,NSString *,NSString *,NSString *);
static NSURL *meizuMetalMissingResource(NSBundle *bundle,NSString *name,NSString *extension,NSString *subdirectory){
 if(![extension isEqualToString:@"metallib"] || !name)return nil;
 NSString *path=bundle.resourcePath;
 if(subdirectory.length)path=[path stringByAppendingPathComponent:subdirectory];
 path=[path stringByAppendingPathComponent:[name stringByAppendingPathExtension:extension]];
 NSString *restored=meizuMetalResourceFile(path);
 return restored?[NSURL fileURLWithPath:restored]:nil;
}
static NSURL *meizuMetalResource(NSBundle *self,SEL cmd,NSString *name,NSString *extension){
 NSURL *url=meizuMetalOriginalResource(self,cmd,name,extension);
 return url?:meizuMetalMissingResource(self,name,extension,nil);
}
static NSURL *meizuMetalResourceIn(NSBundle *self,SEL cmd,NSString *name,NSString *extension,NSString *subdirectory){
 NSURL *url=meizuMetalOriginalResourceIn(self,cmd,name,extension,subdirectory);
 return url?:meizuMetalMissingResource(self,name,extension,subdirectory);
}
static void meizuMetalInstallResources(){
 static dispatch_once_t once;
 dispatch_once(&once,^{
  Method two=class_getInstanceMethod([NSBundle class],@selector(URLForResource:withExtension:));
  Method three=class_getInstanceMethod([NSBundle class],@selector(URLForResource:withExtension:subdirectory:));
  meizuMetalOriginalResource=(decltype(meizuMetalOriginalResource))method_setImplementation(two,(IMP)meizuMetalResource);
  meizuMetalOriginalResourceIn=(decltype(meizuMetalOriginalResourceIn))method_setImplementation(three,(IMP)meizuMetalResourceIn);
 });
}
