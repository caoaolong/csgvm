public class AMemberBase {
    public int inherited = 5;

    public AMemberBase() {
    }

    public AMemberBase(int inherited) {
        this.inherited = inherited;
    }

    public AMemberBase(String tag, int... values) {
        this.tag = tag;
        int sum = 0;
        for (int i = 0; i < values.length; i++) {
            sum += values[i];
        }
        this.inherited = sum;
    }

    public String tag;
}
