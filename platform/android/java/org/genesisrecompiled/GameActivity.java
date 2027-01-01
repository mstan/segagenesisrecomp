package org.genesisrecompiled;

import android.os.Bundle;
import android.system.Os;
import java.io.File;
import java.util.ArrayList;
import org.retroporting.platform.PlatformActivity;

public final class GameActivity extends PlatformActivity {
    @Override protected String[] getLibraries() { return new String[]{"c++_shared","SDL2",BuildConfig.NATIVE_LIBRARY}; }
    @Override protected String[] getArguments() {
        ArrayList<String> args=new ArrayList<>();
        if(BuildConfig.DEBUG) {
            String[] qa=getIntent().getStringArrayExtra("qaArgs");
            if(qa!=null) {
                args.add(new File(getFilesDir(),"game.bin").getAbsolutePath());
                for(String arg:qa)args.add(arg);
            }
        }
        return args.toArray(new String[0]);
    }
    @Override protected void onCreate(Bundle saved) {
        try {
            Os.setenv("GENESIS_USER_DIR",getFilesDir().getAbsolutePath(),true);
            if(BuildConfig.DEBUG && getIntent().hasExtra("qaMute")) {
                if(getIntent().getBooleanExtra("qaMute",false))Os.setenv("SDL_AUDIODRIVER","dummy",true);
                else Os.unsetenv("SDL_AUDIODRIVER");
            }
            if(BuildConfig.DEBUG) {
                String probe=getIntent().getStringExtra("qaRbProbe");
                if(probe!=null && probe.matches("[0-9]+:[0-9]+"))Os.setenv("GENESIS_RB_PROBE",probe,true);
            }
        } catch(Exception failure) { throw new IllegalStateException(failure); }
        super.onCreate(saved);
    }
}
