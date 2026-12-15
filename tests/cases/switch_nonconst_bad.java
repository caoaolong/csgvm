class SwitchNonConstBad {
    public static void main(String[] args) {
        int n = 2;
        switch (n) {
            case n:
                break;
        }
    }
}
