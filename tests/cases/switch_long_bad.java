class SwitchLongBad {
    static final long LABEL = 1L;

    public static void main(String[] args) {
        switch (1) {
            case LABEL:
                break;
        }
    }
}
