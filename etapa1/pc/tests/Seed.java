package test.primepc;

import android.app.Instrumentation;
import android.app.Activity;
import android.os.Bundle;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;

/** Test APK only. Supply the consent sector to a new disk on a fresh AVD.
 * It has no code for writing partitions or EFI variables. */
public final class Seed extends Instrumentation {
    @Override public void onCreate(Bundle args) { super.onCreate(args);start(); }
    @Override public void onStart() {
        Bundle result=new Bundle();
        File dest=new File(getTargetContext().getFilesDir(),"pc.rqvd");
        try(InputStream in=getContext().getAssets().open("consent.rqvd")) {
            if(!dest.createNewFile()) throw new IllegalStateException("Existing disk");
            try(FileOutputStream out=new FileOutputStream(dest)){
                byte[] data=new byte[4096];
                for(int n;(n=in.read(data))>0;) out.write(data,0,n);
                out.getFD().sync();
            }
            result.putString("stage","NEW_EMPTY_TEST_DISK");
            finish(Activity.RESULT_OK,result);
        } catch(Exception e) {
            result.putString("error",e.toString());
            finish(Activity.RESULT_CANCELED,result);
        }
    }
}
