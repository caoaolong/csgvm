public class AMemberBadApi {
    public int value;
    public final int fixed = 3;
    private int secret;

    public AMemberBadApi(int x) {
        this.value = x;
    }

    private AMemberBadApi(String label, int extra) {
        this.value = extra;
    }
}
