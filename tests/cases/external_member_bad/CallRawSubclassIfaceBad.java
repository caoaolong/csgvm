public class CallRawSubclassIfaceBad {
    public static void main(String[] args) {
        AGenericVariance.acceptStringId(new AObjectId());
    }
}
