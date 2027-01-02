package paulscode.android.mupen64plusae.persistent;

import org.junit.Test;

import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

public class FlatGameDataMatcherTest {

    @Test
    public void matchesTruncatedSaveFilenameFormat1() {
        String goodName = "Legend of Zelda, The - Ocarina of Time (USA)";
        String headerName = "THE LEGEND OF ZELDA";
        String md5 = "5BD1FE107BF8106B2AB6650ABECD54D6";

        assertTrue(GamePrefs.matchesFlatGameDataFile(
                "Legend of Zelda, The - Ocarina o-5BD1FE10.sra", goodName, headerName, md5));
        assertTrue(GamePrefs.matchesFlatGameDataFile(
                "Legend of Zelda, The - Ocarina o-5bd1fe10.st0", goodName, headerName, md5));
        assertFalse(GamePrefs.matchesFlatGameDataFile(
                "Legend of Zelda, The - Ocarina o-FFFFFFFF.sra", goodName, headerName, md5));
    }

    @Test
    public void matchesSanitizedSpecialCharacters() {
        String goodName = "007: The World Is Not Enough (USA)";
        String headerName = "007 TWINE";
        String md5 = "ABCDEF1234567890ABCDEF1234567890";

        assertTrue(GamePrefs.matchesFlatGameDataFile(
                "007_ The World Is Not Enough (US-ABCDEF12.eep", goodName, headerName, md5));
        assertTrue(GamePrefs.matchesFlatGameDataFile(
                "007_ The World Is Not Enough (USA).st1", goodName, headerName, md5));
    }

    @Test
    public void matchesUserSavesAndRetroAchievementsCompanion() {
        String goodName = "Super Mario 64 (USA)";
        String headerName = "SUPER MARIO 64";
        String md5 = "20B854B239203BAF6C961B850A4A51A2";

        assertTrue(GamePrefs.matchesFlatGameDataFile(
                "mysave.Super Mario 64 (USA).sav", goodName, headerName, md5));
        assertTrue(GamePrefs.matchesFlatGameDataFile(
                "mysave.Super Mario 64 (USA).sav.rchv", goodName, headerName, md5));
        assertFalse(GamePrefs.matchesFlatGameDataFile(
                "mysave.Mario Kart 64 (USA).sav", goodName, headerName, md5));
    }

    @Test
    public void avoidsPrefixCollisionsAndEmptyNames() {
        assertFalse(GamePrefs.matchesFlatGameDataFile(
                "MARIO PARTY 2.eep", "Mario Party (USA)", "MARIO PARTY", "1111222233334444"));
        assertFalse(GamePrefs.matchesFlatGameDataFile(
                "Mario Party 2 (USA).st0", "Mario Party (USA)", "MARIO PARTY", "1111222233334444"));
        assertTrue(GamePrefs.matchesFlatGameDataFile(
                "MARIO PARTY.eep", "Mario Party (USA)", "MARIO PARTY", "1111222233334444"));

        assertFalse(GamePrefs.matchesFlatGameDataFile("anyfile.sra", "", "", ""));
        assertFalse(GamePrefs.matchesFlatGameDataFile("anyfile.sra", null, null, null));
        assertTrue(GamePrefs.matchesFlatGameDataFile(
                "unknown-12345678.sra", "(unknown rom)", "", "1234567890ABCDEF"));
    }
}
