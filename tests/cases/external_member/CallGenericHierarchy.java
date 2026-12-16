public class CallGenericHierarchy {
    public static void main(String[] args) {
        AStringMiddle middle = new AStringMiddle("mid");
        System.out.println(middle.get().length());
        System.out.println(middle.middleEcho("abcd").length());
        middle.set("xyz");
        System.out.println(middle.value.length());

        AStringId direct = new AStringId();
        System.out.println(direct.id("iface").length());

        AStringChainId chain = new AStringChainId();
        System.out.println(chain.id("chain").length());
    }
}
