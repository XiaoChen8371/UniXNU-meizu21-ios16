#if defined(ARM64_BOARD_CONFIG_SWEET)
	int meizu_ui = 0;
	PE_parse_boot_argn("meizu_ui_compat", &meizu_ui, sizeof(meizu_ui));
	if (meizu_ui == 1 && imgp->ip_ndp != NULL) {
		const char *name = imgp->ip_ndp->ni_cnd.cn_nameptr;
		size_t n = imgp->ip_ndp->ni_cnd.cn_namelen;
		const char *names[] = {"backboardd", "SpringBoard", "containermanagerd", "containermanagerd_system", "mediaserverd", "chronod", "liveactivitiesd", "PosterBoard", "Weather", "com.apple.weatherkit.authservice", "weatherd", "syncdefaultsd"};
		for (unsigned k=0;k<sizeof(names)/sizeof(names[0]);k++) if (strlen(names[k])==n && !strncmp(name,names[k],n)) {
			error=exec_add_user_string(imgp,CAST_USER_ADDR_T("DYLD_INSERT_LIBRARIES=/redwood/lib/libMeizuDesktopCompat.dylib"),UIO_SYSSPACE,TRUE);
			if(error)goto bad;
			if(imgp->ip_argspace<new_ptr_size){error=E2BIG;goto bad;}
			imgp->ip_argspace-=new_ptr_size;imgp->ip_envc++;break;
		}
	}
#endif
