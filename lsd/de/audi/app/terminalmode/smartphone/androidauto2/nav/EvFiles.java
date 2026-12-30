/*
 * EV routing trial (andy83-projects). GPL-3.0-or-later.
 *
 * The two file operations of EvFileWorker and EvChargeLog, in one place so that the host test can
 * make them slow or fail. Java 1.4 source level.
 */
package de.audi.app.terminalmode.smartphone.androidauto2.nav;

import java.io.File;
import java.io.FileOutputStream;

class EvFiles {

    /** All of data in one write. */
    void write(String name, boolean append, byte[] data) throws Exception {
        FileOutputStream os = new FileOutputStream(name, append);
        try {
            os.write(data);
        } finally {
            os.close();
        }
    }

    boolean rename(String from, String to) {
        return new File(from).renameTo(new File(to));
    }
}
