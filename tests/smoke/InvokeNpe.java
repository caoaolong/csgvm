class InvokeNpe {
    public static void main(String[] args) {
        String s = null;
        try {
            s.length();
        } catch (NullPointerException e) {
            System.out.println("virtual");
        }

        InvokeTarget target = null;
        try {
            target.ping();
        } catch (NullPointerException e) {
            System.out.println("interface");
        }
        System.out.println("done");
    }
}

interface InvokeTarget {
    void ping();
}
