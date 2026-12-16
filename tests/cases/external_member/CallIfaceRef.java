interface ExtIfaceUnboundFn {
    String apply(AIDefaultApi api);
}

interface ExtIfaceBoundFn {
    String get();
}

public class CallIfaceRef {
    public static void main(String[] args) {
        AIDefaultImpl impl = new AIDefaultImpl();

        ExtIfaceUnboundFn unbound = AIDefaultApi::greet;
        System.out.println(unbound.apply(impl));

        ExtIfaceBoundFn bound = impl::greet;
        System.out.println(bound.get());
    }
}
